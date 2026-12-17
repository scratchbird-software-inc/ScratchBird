// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_PROOF_R4_FS_ADD_CHILD (filespace catalog P4a, offline ADD FILESPACE; owner 2026-12-10 careful write).
//
// The SERVING child of proof_r4_fs_add: ONE process = ONE production open (StartHostedEngine), the REAL agent frame (L5 + FCMA + PAMA; FCMA launches the L4
// growth worker's ADD task and ends without joining it), and the ENGINE API (engine/internal_api/native_filespace_management_api.hpp) as the only entry. This
// binary compiles native_database_loop.cpp itself with SB_NATIVE_LOOP_TEST_SEAMS (the publish crash points and the forced-end seam; sb_server_core has none).
//
//   add  <db> <locator> <role> <pages> <member page size> <who> [mode]   who: fcma | worker | pama | user ; prints PROOF add ... lines
//        mode: normal (default; then replay + refusals on the same request) | single (one ADD only) | crash1..crash4 (the publish crash points: the process
//        ends with 86) | forced_commit | forced_rollback (T is ended at the verified phase, as a policy forced end would) | cancel (shutdown while the worker
//        is at the file-built phase) | refusals (admission refusals: no effect)
//        NEW (P4b, SB_FILESPACE_LIVE_ADMISSION): crash5 | crash6 (after the PREPARE / after the swap) | live (members before/after read THROUGH THE COHORT,
//        the admission hook's no-durable-effect digests, names / catalog reads and sessions opened before and after the admission, replay, then the
//        same-process close and flock checks) | defer_ownership (the member's flock is held at the verified phase) | identity (the file at the locator
//        is replaced at the verified phase) | multi (six ADDs, one per page size, then close + flock for every file)
//   Every ADD also prints `timing step_ns=.. prepare_ns=..`: the loop step's duration and its admission work (the test seam).
//   open <db>                                                            prints PROOF open / PROOF member / PROOF budget lines (the open's message vector)
//   NEW (P5a): env SB_PROOF_PAGE_BUFFER_POOL_LIMIT=<bytes> (any scenario) serves under that production server.memory.page_buffer_pool_limit_bytes (the
//        process's page-buffer pool limit); a refused open prints REFUSED <code> and one REFUSED_FIELD line per message-vector field
//   OLD (P5a round 1): env SB_PROOF_OPEN_CEILING=<bytes> set the open's budget ceiling through a test seam. Withdrawn with that ceiling (P5a-1).
//   NEW (P5a-1, SB_OPEN_STAGE_MODEL): env SB_PROOF_LEAVE_NATIVE_STORAGE=<bytes> (any scenario): once the open serves, the child takes a REAL page_buffer
//        capacity reservation from the governed memory manager, sized so that exactly <bytes> of page-buffer headroom remain (prints PROOF ballast), and
//        holds it until the process ends: real memory pressure, no seam. Every ADD prints the live admission's need and the headroom it was checked against.
// Every line is key=value; the process ends with CHILD_RESULT failures=N.

#include "disk_device.hpp"
#include "filespace_bootstrap.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "engine/internal_api/native_filespace_management_api.hpp"
#include "server/config.hpp"
#include "server/engine_host.hpp"
#include "server/native_agent_frame.hpp"
#include "server/native_database_loop.hpp"
#include "server/process_crypto_owner.hpp"
#include "uuid.hpp"
#include "native_growth_test_support.hpp"
#include "native_directory_proof_support.hpp"
#include "core/catalog/catalog_isolation_profile.hpp"
#include <openssl/sha.h>
#include <cstring>
#include <cstdlib>

#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace {
namespace srv = scratchbird::server;
namespace dk = scratchbird::storage::disk;
namespace db = scratchbird::storage::database;
namespace api = scratchbird::engine::internal_api;
using scratchbird::core::platform::Uuid;
using u64 = std::uint64_t;
using Clock = std::chrono::steady_clock;

int failures = 0;
void Check(bool condition, const std::string& what) {
  if (condition) return;
  ++failures;
  std::printf("CHECK_FAIL %s\n", what.c_str());
  std::fflush(stdout);
}
void Line(const std::string& tag, const std::string& fields) {
  std::printf("PROOF %s %s\n", tag.c_str(), fields.c_str());
  std::fflush(stdout);
}
std::string Hex(const Uuid& u) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (auto b : u.bytes) {
    out.push_back(digits[b >> 4]);
    out.push_back(digits[b & 15]);
  }
  return out;
}
std::string Num(u64 v) { return std::to_string(v); }
bool WaitFor(const std::function<bool()>& pred, int timeout_ms) {
  const auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
  while (Clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}
Uuid NewId() {
  const auto v = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  return v ? *v : Uuid{};
}

struct Served {
  srv::ServerBootstrapConfig config;
  srv::ServerProcessCryptoOwner crypto;
  srv::HostedEngineResult started;
  std::shared_ptr<srv::NativeDatabaseLoop> loop;
};
// NEW (P5a, SB_OPEN_BUDGET_CEILING): `page_buffer_limit` != 0 sets the PRODUCTION configuration value server.memory.page_buffer_pool_limit_bytes (the
// governed memory policy's page-buffer pool limit = the open's ceiling); 0 keeps the default. A refusal prints every field of its message vector.
bool Serve(Served& s, const std::string& path, std::uint64_t page_buffer_limit = 0) {
  s.config.database_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  s.config.memory_enable_platform_memory_probe = false;
  if (page_buffer_limit) s.config.memory_page_buffer_pool_limit_bytes = page_buffer_limit;
  const auto policy = srv::ResolveServerMemoryAllocationPolicy(s.config);
  if (!policy.ok() || !scratchbird::core::memory::ConfigureDefaultMemoryManager(policy.policy, s.config.memory_policy_provenance).ok() ||
      !s.crypto.Start(s.config, policy).ok())
    return false;
  s.config.database_default_path = path;
  s.started = srv::StartHostedEngine(s.config, nullptr, &s.crypto);
  if (!s.started.ok()) {
    std::printf("REFUSED %s\n", s.started.diagnostics.empty() ? "?" : s.started.diagnostics.front().code.c_str());
    if (!s.started.diagnostics.empty())
      for (const auto& f : s.started.diagnostics.front().fields) std::printf("REFUSED_FIELD %s=%s\n", f.key.c_str(), f.value.c_str());
    std::fflush(stdout);
    return false;
  }
  s.loop = srv::ServedNativeLoopFor(s.started.state, path);
  return s.loop != nullptr;
}

void EmitResult(const std::string& tag, const db::FilespaceAddResult& r) {
  Line(tag, "code=" + std::string(db::FilespaceAddCodeName(r.code)) + " code_num=" + Num(static_cast<unsigned>(r.code)) + " cause=" +
                Num(static_cast<unsigned>(r.cause)) + " detail=" + Num(r.detail) + " os_error=" + std::to_string(r.os_error) + " replayed=" +
                (r.replayed ? "1" : "0") + " state=" + Num(r.state) + " admission=" + Num(static_cast<unsigned>(r.admission)) + " admission_detail=" +
                Num(r.admission_detail) + " admission_requested_bytes=" + Num(r.admission_requested_bytes) + " admission_available_bytes=" +
                Num(r.admission_available_bytes) + " total_pages=" +
                Num(r.total_pages) + " filespace=" + Hex(r.filespace_uuid) + " request=" + Hex(r.request_uuid) + " transaction=" + Hex(r.transaction_uuid));
}

// ---- P4b helpers ----------------------------------------------------------------------------------------------------------------------------------
std::string HexBytes(const std::array<std::uint8_t, 32>& b) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (auto x : b) { out.push_back(digits[x >> 4]); out.push_back(digits[x & 15]); }
  return out;
}
// SHA-256 of a whole file (hex), read by plain stdio: the no-durable-effect witness.
std::string FileSha(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return {};
  const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::array<std::uint8_t, 32> digest{};
  SHA256(bytes.data(), bytes.size(), digest.data());
  return HexBytes(digest);
}
// The members the serving cohort supplies, read THROUGH the cohort (production read-only query), one line each.
void PrintMembers(Served& s, const std::string& tag) {
  const auto v = s.loop->ReadFilespaceMembers();
  Line(tag, "error=" + Num(static_cast<unsigned>(v.error)) + " detail=" + Num(v.detail) + " supplied=" + Num(v.supplied.size()) + " unsupplied=" +
                Num(v.unsupplied.size()));
  for (const auto& f : v.supplied)
    Line(tag + "_fact", "filespace=" + Hex(f.filespace_uuid) + " root=" + (f.root ? "1" : "0") + " live=" + (f.live ? "1" : "0") + " page_size=" +
                            Num(f.page_size_bytes) + " total_pages=" + Num(f.directory_total_pages) + " map_pages=" + Num(f.map_pages) +
                            " allocated=" + Num(f.allocated_pages) + " page_zero_sha256=" + HexBytes(f.page_zero_sha256));
  for (const auto& u : v.unsupplied) Line(tag + "_unsupplied", "filespace=" + Hex(u));
}
void PrintTiming(const std::string& tag) {
  const auto t = srv::NativeFilespacePublishTimingsForTest();
  Line(tag, "step_ns=" + Num(t.step_ns) + " prepare_ns=" + Num(t.prepare_ns));
}
// flock(LOCK_EX|LOCK_NB) on a FRESH descriptor of `path` in this process: 1 = taken (then released), 0 = refused (held), -1 = cannot open.
int TryFlock(const std::filesystem::path& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  const int rc = ::flock(fd, LOCK_EX | LOCK_NB);
  if (rc == 0) (void)::flock(fd, LOCK_UN);
  (void)::close(fd);
  return rc == 0 ? 1 : 0;
}
std::string DirectoryPageDigest(const std::string& root_path) {
  namespace gr = scratchbird::tests::growth;
  namespace dir = scratchbird::tests::directory;
  // the root's page size: try each canonical size (page zero decodes at exactly one)
  for (const std::uint32_t size : {4096u, 8192u, 16384u, 32768u, 65536u, 131072u}) {
    const auto zero = gr::RawPageZero(root_path, size);
    if (!zero || zero->bootstrap.page_size_bytes != size) continue;
    const auto root = dir::DirectoryRoot(*zero);
    if (!root) return "noroot";
    const auto bytes = dir::ReadPageBytes(root_path, size, root->page_number);
    if (!bytes) return "unreadable";
    return std::to_string(dir::Fnv1a64(bytes->data(), bytes->size())) + "@" + std::to_string(size);
  }
  return "nozero";
}
// A client-style session of the L5 principal (session + its first transaction), as the ADD worker opens its own.
struct ClientSession { bool ok = false; Uuid session; u64 order = 0; };
ClientSession OpenClientSession(Served& s, const Uuid& principal, const Uuid& policy) {
  ClientSession out;
  srv::NativeLoopSessionOpenRequest request;
  request.connection_uuid = NewId();
  request.session_uuid = NewId();
  request.attachment_uuid = NewId();
  const auto now = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  request.connection.opened_at_utc_ns = now;
  request.connection.transport = scratchbird::storage::page::LedgerTransport::in_process;
  request.connection.peer_address_type = scratchbird::storage::page::LedgerPeerAddressType::none;
  request.session.principal_uuid = principal;
  request.session.policy_snapshot_uuid = policy;
  request.session.settings.isolation_profile = static_cast<std::uint8_t>(scratchbird::core::catalog::IsolationProfileKind::snapshot_stable);
  request.session.settings.read_only = false;
  request.session.opened_at_utc_ns = now;
  const Uuid session = request.session_uuid;
  const auto opened = s.loop->SubmitOpenSession(std::move(request)).get();
  if (!opened.ok()) return out;
  out.ok = true;
  out.session = session;
  out.order = opened.begun_order;
  return out;
}
bool CommitAndEnd(Served& s, const ClientSession& c) {
  srv::NativeLoopCompleteRequest done;
  done.owner_key = c.session;
  done.transaction_order = c.order;
  done.completion = srv::NativeLoopCompletion::commit;
  const bool committed = s.loop->SubmitCompleteWork(done).get().ok();
  srv::NativeLoopSessionEndRequest end;
  end.session_uuid = c.session;
  end.reason = static_cast<scratchbird::storage::page::LedgerEndReason>(1);
  const bool ended = s.loop->SubmitEndSession(end).get().ok();
  return committed && ended;
}
// After the controller stopped: the same-process flock checks, then the loop close, then the flocks again (L.6).
void CloseAndFlock(Served& s, const std::string& db_path, const std::vector<std::string>& locators) {
  const auto dir_path = std::filesystem::path(db_path).parent_path();
  for (const auto& l : locators) Line("flock_before_close", "locator=" + l + " taken=" + std::to_string(TryFlock(dir_path / l)));
  const auto closed = s.loop->Close();
  Line("loop_close", std::string("ok=") + (closed.ok ? "1" : "0") + " code=" + (closed.ok ? std::string("") : closed.diagnostic.code));
  for (const auto& l : locators) Line("flock_after_close", "locator=" + l + " taken=" + std::to_string(TryFlock(dir_path / l)));
  Line("flock_root_after_close", "taken=" + std::to_string(TryFlock(db_path)));
}

int Add(Served& s, const std::string& path, const std::string& locator, unsigned role, u64 pages, std::uint32_t member_size, const std::string& who,
        const std::string& mode) {
  srv::NativeL5Options o;
  o.database_path = path;
  o.timer_enabled = false;
  std::string error;
  auto c = srv::NativeL5Controller::Start(s.loop, std::move(o), &error);
  Check(c != nullptr, "the L5 controller starts: " + error);
  if (!c) return 1;
  Check(WaitFor([&] { return c->Snapshot().pama_ended >= 1; }, 20000), "PAMA's first reconciliation ends");
  const auto& kit = c->kit();
  const auto view = s.loop->ReadFilespaceCatalog();
  Check(view.ok() && view.has_names, "the committed filespace catalog reads (the primary's name entry is the language source)");
  const auto* profile = dk::FindCanonicalFilespacePageProfileForSize(member_size);
  Check(profile != nullptr, "the member's page size has a canonical profile");
  if (!view.ok() || !profile) return 1;
  db::FilespaceAddRequest r;
  r.request_uuid = NewId();
  r.database_uuid = kit.database_uuid;
  r.page_size_profile_uuid = profile->uuid;
  r.role = static_cast<std::uint16_t>(role);
  r.initial_pages = pages;
  r.locator_kind = 1;
  r.locator_bytes.assign(locator.begin(), locator.end());
  const std::string name = "added_member_" + locator;
  r.names.push_back({view.entry.language_uuid.value, std::vector<std::uint8_t>(name.begin(), name.end())});
  api::NativeFilespaceAuthorization who_auth;
  if (who == "fcma") who_auth.principal_uuid = kit.agents.fcma.principal_uuid;
  else if (who == "worker") who_auth.principal_uuid = kit.agents.growth_worker.principal_uuid;
  else if (who == "pama") who_auth.principal_uuid = kit.agents.pama.principal_uuid;
  else who_auth.principal_uuid = NewId();  // a principal that is no agent of this database (the user path: RED-by-design until the user + role projection)
  Line("agents", "fcma=" + Hex(kit.agents.fcma.principal_uuid) + " worker=" + Hex(kit.agents.growth_worker.principal_uuid) + " worker_type=" +
                     Hex(kit.agents.growth_worker.agent_type_uuid) + " pama_lifecycle=" + (kit.agents.pama.right_lifecycle_control ? "1" : "0") + " database=" + Hex(kit.database_uuid) + " root_filespace=" + Hex(kit.filespace_uuid));
  if (mode.rfind("crash", 0) == 0) srv::SetNativeFilespacePublishCrashPointForTest(std::stoi(mode.substr(5)));
  const std::uint64_t cancels_before = c->Snapshot().cancels_sent;
  std::thread stopper;
  std::atomic<bool> hook_ran{false}, forced_ok{false};
  if (mode == "forced_commit" || mode == "forced_rollback") {
    const bool commit = mode == "forced_commit";
    auto loop = s.loop;
    srv::SetFilespaceAddPhaseHookForTest([&, loop, commit](srv::FilespaceAddPhase phase, const Uuid& session, u64 order, const Uuid& txn) {
      if (phase != srv::FilespaceAddPhase::verified) return;
      hook_ran = true;
      forced_ok = loop->ForceEndTransactionForTest(session, order, commit);
      Line("forced", "commit=" + std::string(commit ? "1" : "0") + " ok=" + (forced_ok ? "1" : "0") + " order=" + Num(order) + " transaction=" + Hex(txn));
    });
  } else if (mode == "cancel") {
    srv::NativeL5Controller* raw = c.get();
    srv::SetFilespaceAddPhaseHookForTest([&, raw](srv::FilespaceAddPhase phase, const Uuid&, u64, const Uuid&) {
      if (phase != srv::FilespaceAddPhase::file_built) return;
      hook_ran = true;
      stopper = std::thread([raw] { raw->Stop(); });  // shutdown: L5 drains, the ADD worker gets its cancel
      // wait until the cancel was SENT (a condition, not a delay), then let the worker go on to its next cancel check
      WaitFor([&] { return raw->Snapshot().cancels_sent > cancels_before; }, 20000);
    });
  }
  // ---- P4b modes ----------------------------------------------------------------------------------------------------------------------------------
  const auto dir_path = std::filesystem::path(path).parent_path();
  int held = -1;  // defer_ownership: another owner's flock on the member (a raw descriptor: closable from any thread), from the verified phase
  if (mode == "defer_ownership" || mode == "identity") {
    const auto member_path = dir_path / locator;
    const std::string root_copy = path;
    srv::SetFilespaceAddPhaseHookForTest([&, member_path, root_copy](srv::FilespaceAddPhase phase, const Uuid&, u64, const Uuid&) {
      if (phase != srv::FilespaceAddPhase::verified) return;
      hook_ran = true;
      if (mode == "defer_ownership") {
        held = ::open(member_path.c_str(), O_RDONLY | O_CLOEXEC);
        const bool locked = held >= 0 && ::flock(held, LOCK_EX | LOCK_NB) == 0;
        Line("held", std::string("ok=") + (locked ? "1" : "0"));
      } else {
        // the file the worker verified is moved aside and ANOTHER native file (a copy of the root: same database, other filespace) takes its path
        std::error_code ec;
        std::filesystem::rename(member_path, member_path.string() + ".made", ec);
        const bool moved = !ec;
        std::filesystem::copy_file(root_copy, member_path, ec);
        Line("replaced", std::string("moved=") + (moved ? "1" : "0") + " copied=" + (ec ? "0" : "1"));
      }
    });
  }
  std::string hook_member_digest, hook_directory_digest;
  if (mode == "live") {
    const auto member_path = dir_path / locator;
    srv::SetNativeFilespaceAdmissionHookForTest([&, member_path](const Uuid&) {
      hook_member_digest = FileSha(member_path);
      hook_directory_digest = DirectoryPageDigest(path);
    });
    PrintMembers(s, "members_before");
  }
  ClientSession before;
  if (mode == "live") {
    before = OpenClientSession(s, kit.agents.l5.principal_uuid, kit.policy_snapshot_uuid);
    Line("session_before", std::string("ok=") + (before.ok ? "1" : "0"));
  }
  srv::NativeL5FilespaceManagementPort port(c.get());
  if (mode == "multi") {
    std::vector<std::string> locators;
    for (const std::uint32_t size : {4096u, 8192u, 16384u, 32768u, 65536u, 131072u}) {
      const auto* p = dk::FindCanonicalFilespacePageProfileForSize(size);
      auto q = r;
      q.request_uuid = NewId();
      q.page_size_profile_uuid = p->uuid;
      q.initial_pages = scratchbird::tests::growth::MemberTotal(size);  // OLD SmallTotal (2026-12-15: a member carries no pack; same figure)
      const std::string loc = "m_" + std::to_string(size) + ".sbfs";
      q.locator_bytes.assign(loc.begin(), loc.end());
      const std::string nm = "added_member_" + loc;
      q.names = {{view.entry.language_uuid.value, std::vector<std::uint8_t>(nm.begin(), nm.end())}};
      EmitResult("add_" + std::to_string(size), api::FilespaceAdd(&port, who_auth, q));
      PrintTiming("timing_" + std::to_string(size));
      PrintMembers(s, "members_" + std::to_string(size));
      Line("names_" + std::to_string(size), "error=" + Num(static_cast<unsigned>(s.loop->SubmitReadNamesSnapshot().get().error)));
      locators.push_back(loc);
    }
    // After all six (the root S now serves members of every size): the credential tier (a login-material read of the L5 agent principal: a
    // VERDICT is the read working, an infrastructure cause is not), a client session that commits, and the committed catalog.
    {
      // through the production login path (the loop's own credential memory holds the password): selection fixed to the L5 principal
      const Uuid principal = kit.agents.l5.principal_uuid;
      std::string password = "not-the-password";
      api::NativeLoginAttemptResult attempt;
      const auto scope = s.loop->SubmitLoginAttempt([principal] {
        api::NativeLoginSelection sel;
        sel.error = api::NativeLoginSelectionError::none;
        sel.principal_uuid = principal;
        return sel;
      }, password, &attempt).get();
      srv::NativeDatabaseLoop::FinishLoginAttempt(scope, password, &attempt);
      Line("login_after_all", std::string("alloc=1 scope=") + api::NativeLoginScopeErrorName(attempt.scope_error) + " error=" +
                                  srv::NativeLoginMaterialErrorName(attempt.material_error));
    }
    {
      const auto cs = OpenClientSession(s, kit.agents.l5.principal_uuid, kit.policy_snapshot_uuid);
      Line("session_after_all", std::string("ok=") + (cs.ok && CommitAndEnd(s, cs) ? "1" : "0"));
      const auto catalog = s.loop->ReadFilespaceCatalog();
      Line("catalog_after_all", std::string("ok=") + (catalog.ok() ? "1" : "0") + " members=" + Num(catalog.members.size()));
    }
    c->Stop();
    CloseAndFlock(s, path, locators);
    return 0;
  }
  if (mode == "refusals") {
    const auto emit = [&](const std::string& tag, db::FilespaceAddRequest q) {
      q.request_uuid = NewId();
      EmitResult(tag, api::FilespaceAdd(&port, who_auth, q));
    };
    auto q = r;
    const std::string sub = "sub/dir.sbfs";
    q.locator_bytes.assign(sub.begin(), sub.end());
    emit("ref_subdir", q);
    q = r;
    q.locator_kind = 2;
    emit("ref_kind2", q);
    q = r;
    q.page_size_profile_uuid = NewId();
    emit("ref_profile", q);
    q = r;
    q.initial_pages = 2;
    emit("ref_size", q);
    q = r;
    q.role = 1;
    emit("ref_role", q);
    q = r;
    q.names.clear();
    emit("ref_noname", q);
    {
      // a foreign file already at the locator: never touched
      const auto foreign = std::filesystem::path(path).parent_path() / (locator + "_foreign");
      std::ofstream(foreign) << "not a filespace";
      q = r;
      const std::string f = locator + "_foreign";
      q.locator_bytes.assign(f.begin(), f.end());
      emit("ref_foreign", q);
    }
    c->Stop();
    return 0;
  }
  const auto first = api::FilespaceAdd(&port, who_auth, r);
  EmitResult("add", first);
  PrintTiming("timing");
  if (mode == "defer_ownership") {
    if (held >= 0) (void)::close(held);  // the other owner lets go: the next open admits the member
    held = -1;
    PrintMembers(s, "members_after");
  }
  if (mode == "live") {
    srv::SetNativeFilespaceAdmissionHookForTest({});
    const auto member_path = dir_path / locator;
    const auto after_member = FileSha(member_path);
    const auto after_directory = DirectoryPageDigest(path);
    Line("nodurable", std::string("hook_ran=") + (hook_member_digest.empty() ? "0" : "1") + " member_equal=" +
                          (!hook_member_digest.empty() && hook_member_digest == after_member ? "1" : "0") + " directory_equal=" +
                          (!hook_directory_digest.empty() && hook_directory_digest == after_directory ? "1" : "0"));
    PrintMembers(s, "members_after");
    const auto names = s.loop->SubmitReadNamesSnapshot().get();
    Line("names_after", "error=" + Num(static_cast<unsigned>(names.error)));
    const auto catalog = s.loop->ReadFilespaceCatalog();
    Line("catalog_after", std::string("ok=") + (catalog.ok() ? "1" : "0") + " members=" + Num(catalog.members.size()) + " error=" +
                              Num(static_cast<unsigned>(catalog.error)));
    Line("session_before_commit", std::string("ok=") + (before.ok && CommitAndEnd(s, before) ? "1" : "0"));
    const auto after = OpenClientSession(s, kit.agents.l5.principal_uuid, kit.policy_snapshot_uuid);
    Line("session_after", std::string("ok=") + (after.ok && CommitAndEnd(s, after) ? "1" : "0"));
    EmitResult("replay", api::FilespaceAdd(&port, who_auth, r));
    c->Stop();
    Check(WaitFor([&] { return c->Snapshot().add_running == false; }, 5000), "no ADD worker runs after Stop");
    // the agent frame starts again over the grown cohort (its sessions and transactions run after the admission)
    {
      srv::NativeL5Options o2;
      o2.database_path = path;
      o2.timer_enabled = false;
      std::string error2;
      auto again = srv::NativeL5Controller::Start(s.loop, std::move(o2), &error2);
      const bool reconciled = again && WaitFor([&] { return again->Snapshot().pama_ended >= 1; }, 20000);
      Line("l5_restart", std::string("ok=") + (again ? "1" : "0") + " pama_reconciled=" + (reconciled ? "1" : "0"));
      if (again) again->Stop();
    }
    CloseAndFlock(s, path, {locator});
    return 0;
  }
  if (stopper.joinable()) stopper.join();
  srv::SetFilespaceAddPhaseHookForTest({});
  Line("hook", std::string("ran=") + (hook_ran ? "1" : "0") + " forced_ok=" + (forced_ok ? "1" : "0"));
  if (mode == "cancel") {
    Check(WaitFor([&] { return c->Snapshot().add_running == false; }, 5000), "no ADD worker runs after the shutdown");
    return 0;
  }
  if (mode == "forced_commit" || mode == "forced_rollback") {
    // the session's replacement transaction (forced commit) or none (rollback): either way the ADD wrote nothing into it
    const auto view = s.loop->ReadFilespaceCatalog();
    Line("after", "members=" + Num(view.members.size()) + " locators=" + Num(view.locators.size()) + " slots=" + Num(view.slots.size()));
  }
  const auto snap = c->Snapshot();
  Line("frame", "add_started=" + Num(snap.add_started) + " fcma_started=" + Num(snap.fcma_started) + " worker_started=" + Num(snap.worker_started));
  if (first.ok() && mode == "normal") {
    // the same request again: replayed from the COMMITTED manifest (creation_request_uuid), nothing new written
    const auto again = api::FilespaceAdd(&port, who_auth, r);
    EmitResult("replay", again);
    // the same request UUID with a different locator: REQUEST_RETRY_CONFLICT
    auto changed = r;
    const std::string other = locator + "_other";
    changed.locator_bytes.assign(other.begin(), other.end());
    EmitResult("retry_conflict", api::FilespaceAdd(&port, who_auth, changed));
    // a NEW request at the now-bound locator: LOCATOR_IN_USE (locator_bound)
    auto bound = r;
    bound.request_uuid = NewId();
    bound.names[0].name.push_back('2');
    EmitResult("bound", api::FilespaceAdd(&port, who_auth, bound));
    // a NEW request with the same name (and a new locator): NAME_CONFLICT; nothing is created at the new locator
    auto named = r;
    named.request_uuid = NewId();
    const std::string fresh = locator + "_named";
    named.locator_bytes.assign(fresh.begin(), fresh.end());
    EmitResult("name_conflict", api::FilespaceAdd(&port, who_auth, named));
  }
  c->Stop();
  Check(WaitFor([&] { return c->Snapshot().add_running == false; }, 5000), "no ADD worker runs after Stop");
  return 0;
}

int Open(Served& s) {
  PrintMembers(s, "open_members");  // NEW (P4b): what the open supplies, read through the cohort (live=0: supplied by the open)
  const auto& d = s.started.state.databases.front();
  Line("open", "mode=" + d.native_open_mode + " members=" + Num(d.native_members.size()));
  // OLD (P5a round 1): the open's governed bytes and the ceiling. NEW (P5a-1, SB_OPEN_STAGE_MODEL): the stage model's C1 (as checked), the headroom it was
  // checked against, and the model fed the measured credential tier and final scale (the open's real peak); the loop's facts, read on the loop thread.
  {
    srv::NativeLoopServingFacts f{};
    const auto scope = s.loop->SubmitReadScope([&](const srv::NativeLoopReadTransaction&) {
      if (const auto facts = s.loop->FactsOnLoopThread()) f = *facts;
    }).get();
    (void)scope;
    Line("budget", "c1_bytes=" + Num(f.open_stage_c1_bytes) + " c1_stage=" + Num(f.open_stage_c1_stage) + " headroom_bytes=" + Num(f.open_stage_headroom_bytes) +
                       " peak_bytes=" + Num(f.open_stage_peak_bytes) + " peak_stage=" + Num(f.open_stage_peak_stage) + " catalog_scale=" +
                       Num(f.open_catalog_scale) + " policy_page_buffer_limit=" +
                       Num(scratchbird::core::memory::DefaultMemoryManager().policy().page_buffer_pool_limit_bytes));
  }
  for (const auto& m : d.native_members)
    Line("member", "filespace=" + Hex(m.filespace_uuid) + " disposition=" + m.disposition + " class=" + m.reconcile_class + " info=" + m.informational_code +
                       " catalog=" + (m.has_catalog ? "1" : "0") + " directory=" + (m.has_directory ? "1" : "0") + " supplied=" + (m.supplied ? "1" : "0") +
                       " root=" + (m.is_root ? "1" : "0") + " role=" + Num(m.role) + " catalog_state=" + Num(m.catalog_state) + " directory_state=" +
                       Num(m.directory_state) + " stamped_role=" + Num(m.stamped_role) + " stamped_state=" + Num(m.stamped_state) + " page_size=" +
                       Num(m.page_size_bytes) + " floor=" + Num(m.floor_pages) + " page_zero_total=" + Num(m.page_zero_total_pages));
  (void)s;
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  const std::string scenario = argv[1], path = argv[2];
  Served served;
  // NEW (P5a): SB_PROOF_PAGE_BUFFER_POOL_LIMIT (every scenario) = the production configuration value the child serves under.
  const char* limit_text = std::getenv("SB_PROOF_PAGE_BUFFER_POOL_LIMIT");
  const std::uint64_t limit = limit_text ? std::stoull(limit_text) : 0;
  if (!Serve(served, path, limit)) {
    std::printf("CHILD_RESULT failures=1 reason=serve\n");
    return 1;
  }
  // NEW (P5a-1): SB_PROOF_LEAVE_NATIVE_STORAGE = the page-buffer headroom to leave, by a real capacity reservation held to the end of the process.
  std::unique_ptr<scratchbird::core::memory::MemoryCapacityReservation> ballast;
  if (const char* leave_text = std::getenv("SB_PROOF_LEAVE_NATIVE_STORAGE")) {
    namespace m = scratchbird::core::memory;
    const std::uint64_t leave = std::stoull(leave_text);
    m::MemoryTag tag;
    tag.category = m::MemoryCategory::page_buffer;
    tag.purpose = "proof ballast";
    auto* allocator = m::DefaultMemoryManager().allocator();
    const auto before = allocator->AvailableCapacity(tag);
    if (!before.ok() || before.available_bytes <= leave) {
      std::printf("CHILD_RESULT failures=1 reason=ballast_headroom available=%llu leave=%llu\n",
                  static_cast<unsigned long long>(before.available_bytes), static_cast<unsigned long long>(leave));
      return 1;
    }
    auto reserved = allocator->ReserveCapacity(before.available_bytes - leave, tag);
    const auto after = allocator->AvailableCapacity(tag);
    if (!reserved.ok() || !after.ok() || after.available_bytes != leave) {
      std::printf("CHILD_RESULT failures=1 reason=ballast_reserve\n");
      return 1;
    }
    ballast = std::move(reserved.reservation);
    Line("ballast", "reserved_bytes=" + Num(before.available_bytes - leave) + " headroom_bytes=" + Num(after.available_bytes));
  }
  int rc = 2;
  if (scenario == "open") rc = Open(served);
  else if (scenario == "add" && argc >= 8)
    rc = Add(served, path, argv[3], static_cast<unsigned>(std::stoul(argv[4])), std::stoull(argv[5]), static_cast<std::uint32_t>(std::stoul(argv[6])), argv[7],
             argc >= 9 ? std::string(argv[8]) : std::string("normal"));
  std::printf("CHILD_RESULT failures=%d rc=%d\n", failures, rc);
  std::fflush(stdout);
  return failures == 0 && rc == 0 ? 0 : 1;
}
