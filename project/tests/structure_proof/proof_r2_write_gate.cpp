// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R2_WRITE_GATE (SU-1, owner 2026-12-12; spec keys SB_CLARIFY_STARTUP_SEQUENCE_2026_12_12,
// SB_CLARIFY_SIMULATED_READ_ONLY_TXN).
//
// On a production-created file at page size S, each scenario in its own child process (the production StartHostedEngine, no coordinator
// unless stated):
//   A. OPEN WRITES NOTHING, DEAD-MARKS NOTHING (proof_r2_open_no_deadmark). A child leaves a transaction ACTIVE and dies (_Exit, no close).
//      A second child opens the file: the adopt reports it in progress, the database serves, and the file is byte-identical across that open
//      and its clean close (no gate opened: nothing can be written).
//   B. THE GATE (refusals). Every filespace of the open starts read_only; the primary is not writable. A transaction begin and a ledger
//      append are refused DATABASE.WRITE_GATE_CLOSED; OpenWriteGate refuses an unknown filespace (DATABASE.WRITE_GATE_UNKNOWN_FILESPACE);
//      opening the primary makes it read_write; a second open refuses DATABASE.WRITE_GATE_NOT_READ_ONLY; then a begin is written.
//   C. SIMULATED SESSIONS (proof_r2_simulated_session, loop level). With the gate closed a CLIENT session opens in memory_simulated mode:
//      order 0, a memory UUIDv7, nothing written; commit gives MGA.TXN.SIMULATED_COMMIT_NOT_WRITTEN and the next memory transaction;
//      a durable begin for that session is refused MGA.TXN.SIMULATED_WRITE_NOT_YET_SUPPORTED; rollback and end work in memory. An AGENT
//      (its provisioned principal) is refused DATABASE.WRITE_GATE_CLOSED, never simulated. The file is byte-identical across the child.
//   D. STARTUP ORDER (proof_r2_startup_order). L5 is started on the served loop: the gate decision comes only after PAMA's first run ended,
//      and the primary is then read_write.
//   NEW (SU-1 round 5, SB_NATIVE_WRITE_GATE_STARTUP_ONLY): the gate is a STARTUP step. A: the opener's boundary seals the pass. C: after the
//      simulated work the pass is sealed with NO gate opened; OpenWriteGate of the primary is then refused DATABASE.WRITE_GATE_STARTUP_PASS_ENDED
//      and the primary stays not writable. D: L5's pass is sealed when the gate decision is signalled.
// NOT covered here (reported): the SBPS endpoint/listeners-after-gate order in a full SBsrv run (code order in ipc_server.cpp); a primary in
// durable state read_only (2) end to end (no setter exists: SB_CLARIFY_FILESPACE_READ_ONLY_SETTER_GAP).

#include "growth_proof_main.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "server/config.hpp"
#include "server/engine_host.hpp"
#include "server/native_agent_frame.hpp"
#include "server/native_database_loop.hpp"
#include "server/process_crypto_owner.hpp"
#include "disk_device.hpp"
#include "filespace_page_zero.hpp"
#include "uuid.hpp"
#include "native_offline_file_reader.hpp"

#include <sys/wait.h>

#include <chrono>
#include <thread>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace srv = scratchbird::server;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using scratchbird::core::platform::Uuid;
using TE = srv::NativeLoopTransactionError;
using u64 = std::uint64_t;
using u32 = std::uint32_t;

int child_failures = 0;
void ChildCheck(bool ok, const std::string& what) {
  if (ok) return;
  ++child_failures;
  std::printf("CHECK_FAIL %s\n", what.c_str());
  std::fflush(stdout);
}
Uuid NewId() {
  const auto v = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  return v ? *v : Uuid{};
}
std::string Code(TE e) { return srv::NativeLoopTransactionErrorCode(e); }
std::vector<char> ReadAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
std::map<std::string, std::string> Fields(const std::string& line) {
  std::map<std::string, std::string> out;
  std::stringstream in(line);
  std::string word;
  while (in >> word)
    if (const auto eq = word.find('='); eq != std::string::npos) out[word.substr(0, eq)] = word.substr(eq + 1);
  return out;
}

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
  return s.loop != nullptr;
}
int Finish(Served& s) {
  if (s.loop) ChildCheck(s.loop->Close().ok, "the loop closes cleanly");
  std::printf("CHILD_RESULT failures=%d\n", child_failures);
  std::fflush(stdout);
  return child_failures == 0 ? 0 : 1;
}
srv::NativeLoopBeginRequest BeginRequest(const Uuid& owner) {
  srv::NativeLoopBeginRequest r;
  r.owner_key = owner;
  r.isolation_profile = 2;  // IsolationProfileKind::read_committed_statement
  return r;
}
srv::NativeLoopSessionOpenRequest SessionRequest(const Uuid& principal) {
  srv::NativeLoopSessionOpenRequest r;
  r.connection_uuid = NewId();
  r.session_uuid = NewId();
  r.attachment_uuid = NewId();
  r.session.principal_uuid = principal;
  r.session.opened_at_utc_ns = 1;
  return r;
}

// ---- A. ----
int ChildLeaveActive(const std::string& path) {
  Served s;
  if (!Serve(s, path)) return 1;
  // OLD: only primary_open was checked. NEW (SU-1 round 5): the boundary also seals the startup gate pass.
  const auto boundary = srv::OpenNativeWriteGatesAtBoundary(s.started.state, path);
  ChildCheck(boundary.primary_open, "A: the opener opened the primary's gate");
  ChildCheck(boundary.pass_sealed && s.loop->WriteGatePassEnded(), "A: the opener's boundary sealed the startup gate pass");
  const auto begun = s.loop->SubmitBeginWork(BeginRequest(NewId())).get();
  ChildCheck(begun.ok() && begun.begun_order != 0, "A: a transaction began: " + Code(begun.error));
  std::printf("ACTIVE order=%llu\n", static_cast<unsigned long long>(begun.begun_order));
  std::printf("CHILD_RESULT failures=%d\n", child_failures);
  std::fflush(stdout);
  std::_Exit(child_failures == 0 ? 0 : 1);  // a crash: no rollback, no close
}
int ChildAdopt(const std::string& path) {
  Served s;
  if (!Serve(s, path)) return 1;
  // The adopt facts as the server reports them (the hosted snapshot; no loop test seam).
  ChildCheck(!s.started.state.databases.empty(), "A: the hosted state lists the database");
  if (!s.started.state.databases.empty()) {
    const auto& db = s.started.state.databases.front();
    std::printf("ADOPT ran=%d in_progress=%llu next=%llu serving=%s\n", db.native_adopt_ran ? 1 : 0,
                static_cast<unsigned long long>(db.native_adopt_in_progress), static_cast<unsigned long long>(db.native_adopt_next_transaction),
                db.native_serving_state.c_str());
  }
  ChildCheck(!s.loop->PrimaryWritable(), "A: the primary is not writable after the open (no gate opened)");
  return Finish(s);
}

// ---- B. ----
int ChildGate(const std::string& path) {
  Served s;
  if (!Serve(s, path)) return 1;
  auto& loop = *s.loop;
  const auto entries = loop.WriteGateEntries();
  ChildCheck(!entries.empty() && entries.front().primary, "B: the gate lists the primary first");
  for (const auto& e : entries)
    ChildCheck(e.disposition == srv::NativeFilespaceDisposition::read_only, "B: every filespace of the open starts read_only");
  ChildCheck(!loop.PrimaryWritable(), "B: the primary is not writable before the gate");
  // SU-1 follow-on item 6: the per-filespace gate (primary or member) answers from the same entries.
  ChildCheck(!entries.empty() && !loop.FilespaceWritable(entries.front().filespace_uuid), "B: FilespaceWritable(primary) is false before the gate");
  ChildCheck(!loop.FilespaceWritable(NewId()) && !loop.FilespaceWritable(Uuid{}), "B: an unknown or nil filespace is never writable");
  const auto refused = loop.SubmitBeginWork(BeginRequest(NewId())).get();
  ChildCheck(refused.error == TE::write_gate_closed && refused.writes == 0 && refused.syncs == 0,
             "B: a begin is refused " + Code(TE::write_gate_closed) + ", got " + Code(refused.error));
  ChildCheck(Code(TE::write_gate_closed) == "DATABASE.WRITE_GATE_CLOSED" &&
                 Code(TE::write_gate_closed) != "MGA.TXN.READ_ONLY_WRITE_ATTEMPT",
             "B: the gate has its own DATABASE.* code (A-4)");
  pg::SessionLedgerRecord record;
  record.record_uuid = NewId();
  record.body = pg::LedgerConnectionRecord{};
  const auto ledger = loop.SubmitAppendLedgerRecord(record).get();
  ChildCheck(ledger.error == TE::write_gate_closed && ledger.writes == 0, "B: a ledger append is refused " + Code(TE::write_gate_closed));
  const auto unknown = loop.SubmitOpenWriteGate(NewId()).get();
  ChildCheck(unknown.error == TE::write_gate_unknown_filespace && Code(unknown.error) == "DATABASE.WRITE_GATE_UNKNOWN_FILESPACE",
             "B: OpenWriteGate of an unknown filespace is refused: " + Code(unknown.error));
  const auto primary = entries.empty() ? Uuid{} : entries.front().filespace_uuid;
  const auto opened = loop.SubmitOpenWriteGate(primary).get();
  ChildCheck(opened.ok() && opened.before == srv::NativeFilespaceDisposition::read_only &&
                 opened.after == srv::NativeFilespaceDisposition::read_write && loop.PrimaryWritable(),
             "B: OpenWriteGate(primary) makes it read_write: " + Code(opened.error));
  ChildCheck(loop.FilespaceWritable(primary), "B: FilespaceWritable(primary) is true after its gate opened");
  for (const auto& e : loop.WriteGateEntries())
    ChildCheck(loop.FilespaceWritable(e.filespace_uuid) == (e.disposition == srv::NativeFilespaceDisposition::read_write),
               "B: FilespaceWritable follows each entry's disposition");
  const auto again = loop.SubmitOpenWriteGate(primary).get();
  ChildCheck(again.error == TE::write_gate_not_read_only && Code(again.error) == "DATABASE.WRITE_GATE_NOT_READ_ONLY",
             "B: a second OpenWriteGate is refused: " + Code(again.error));
  const auto written = loop.SubmitBeginWork(BeginRequest(NewId())).get();
  ChildCheck(written.ok() && written.begun_order != 0 && written.writes > 0, "B: after the gate a begin is written: " + Code(written.error));
  std::printf("GATE opened=1\n");
  return Finish(s);
}

// ---- C. ----
int ChildSimulated(const std::string& path) {
  Served s;
  if (!Serve(s, path)) return 1;
  auto& loop = *s.loop;
  ChildCheck(!loop.PrimaryWritable(), "C: the primary is not writable (gate closed)");
  const auto kit = loop.BuildGrowthKit();
  ChildCheck(kit != nullptr && !kit->agents.fcma.principal_uuid.is_nil(), "C: the open read the FCMA principal");
  // An agent: refused, never downgraded (A-9: by its provisioned principal).
  if (kit) {
    for (const auto* fact : {&kit->agents.fcma, &kit->agents.pama, &kit->agents.growth_worker, &kit->agents.l5}) {
      if (fact->principal_uuid.is_nil()) continue;
      const auto agent = loop.SubmitOpenSession(SessionRequest(fact->principal_uuid)).get();
      ChildCheck(agent.error == TE::write_gate_closed && !agent.simulated && agent.writes == 0,
                 "C: an agent session is refused DATABASE.WRITE_GATE_CLOSED, not simulated: " + Code(agent.error));
    }
  }
  // A client.
  const auto client = SessionRequest(NewId());
  const auto opened = loop.SubmitOpenSession(client).get();
  ChildCheck(opened.ok() && opened.simulated && opened.begun_order == 0 && !opened.begun_uuid.is_nil() && opened.writes == 0 &&
                 opened.syncs == 0 && opened.session_ordinal == 0,
             "C: a client session opens SIMULATED: order 0, a memory UUID, nothing written: " + Code(opened.error));
  ChildCheck(opened.begun_uuid.bytes[6] >> 4 == 7, "C: the memory transaction UUID is a UUIDv7");
  const auto durable = loop.SubmitBeginWork(BeginRequest(client.session_uuid)).get();
  ChildCheck(durable.error == TE::simulated_write_not_yet_supported && Code(durable.error) == "MGA.TXN.SIMULATED_WRITE_NOT_YET_SUPPORTED",
             "C: a durable begin for the simulated session is refused: " + Code(durable.error));
  srv::NativeLoopCompleteAndBeginRequest commit;
  commit.owner_key = client.session_uuid;
  commit.transaction_order = 0;
  commit.completion = srv::NativeLoopCompletion::commit;
  const auto committed = loop.SubmitCompleteAndBeginWork(commit).get();
  ChildCheck(committed.ok() && committed.simulated && committed.simulated_commit_not_written && committed.committed &&
                 committed.completed_order == 0 && committed.begun_order == 0 && !committed.begun_uuid.is_nil() &&
                 !(committed.begun_uuid == opened.begun_uuid) && committed.writes == 0,
             "C: COMMIT succeeds with SIMULATED_COMMIT_NOT_WRITTEN and gives the next memory transaction");
  srv::NativeLoopCompleteRequest wrong;
  wrong.owner_key = client.session_uuid;
  wrong.transaction_order = 5;
  wrong.completion = srv::NativeLoopCompletion::rollback;
  ChildCheck(loop.SubmitCompleteWork(wrong).get().error == TE::invalid_request, "C: a simulated transaction has no number but 0");
  srv::NativeLoopCompleteRequest rollback = wrong;
  rollback.transaction_order = 0;
  const auto rolled = loop.SubmitCompleteWork(rollback).get();
  ChildCheck(rolled.ok() && rolled.simulated && !rolled.committed && rolled.writes == 0, "C: ROLLBACK discards in memory");
  srv::NativeLoopSessionEndRequest end;
  end.session_uuid = client.session_uuid;
  end.reason = pg::LedgerEndReason::closed_by_client;
  const auto ended = loop.SubmitEndSession(end).get();
  // A simulated end records nothing (ended_recorded false); ok() accepts it through `simulated`.
  ChildCheck(ended.ok() && ended.simulated && ended.error == TE::none && !ended.ended_recorded && ended.writes == 0 && ended.syncs == 0 &&
                 ended.transactions_rolled_back == 1,
             "C: the simulated session ends in memory (nothing recorded): " + Code(ended.error) + " writes=" + std::to_string(ended.writes));
  ChildCheck(loop.SubmitEndSession(end).get().error == TE::invalid_request, "C: and is gone");
  // A second client left open: the close ends it in memory (EndAllSessionsAtClose writes nothing for it).
  const auto left = loop.SubmitOpenSession(SessionRequest(NewId())).get();
  ChildCheck(left.ok() && left.simulated, "C: a second simulated session (left open for the close)");
  // NEW (SU-1 round 5, SB_NATIVE_WRITE_GATE_STARTUP_ONLY): the pass sealed with NO gate opened (static media / critical failure): the primary's
  // gate is refused for the rest of the process, so the simulated sessions' no-write state is permanent.
  ChildCheck(!loop.WriteGatePassEnded(), "C: the startup gate pass is not sealed before the opener seals it");
  ChildCheck(loop.EndWriteGatePass() && loop.WriteGatePassEnded(), "C: the opener seals the startup gate pass without opening a gate");
  {
    const auto entries = loop.WriteGateEntries();
    const auto primary = entries.empty() ? Uuid{} : entries.front().filespace_uuid;
    const auto late = loop.SubmitOpenWriteGate(primary).get();
    ChildCheck(late.error == TE::write_gate_startup_pass_ended && Code(late.error) == "DATABASE.WRITE_GATE_STARTUP_PASS_ENDED" &&
                   late.after == srv::NativeFilespaceDisposition::read_only && !loop.PrimaryWritable(),
               "C: OpenWriteGate of the primary after the pass is refused DATABASE.WRITE_GATE_STARTUP_PASS_ENDED: " + Code(late.error));
    const auto again = srv::OpenNativeWriteGatesAtBoundary(s.started.state, path);
    ChildCheck(again.loop_found && !again.primary_open && !again.results.empty() &&
                   again.results.front().second == "DATABASE.WRITE_GATE_STARTUP_PASS_ENDED" && !loop.PrimaryWritable(),
               "C: a later boundary cannot open the primary either");
    const auto durable = loop.SubmitBeginWork(BeginRequest(NewId())).get();
    ChildCheck(durable.error == TE::write_gate_closed && durable.writes == 0, "C: a begin after the seal is still refused DATABASE.WRITE_GATE_CLOSED");
  }
  std::printf("SIMULATED ok=1\n");
  return Finish(s);
}

// ---- D. ----
int ChildStartupOrder(const std::string& path) {
  Served s;
  if (!Serve(s, path)) return 1;
  ChildCheck(!s.loop->PrimaryWritable(), "D: the primary is not writable before L5");
  srv::NativeL5Options options;
  options.database_path = path;
  options.timer_enabled = false;
  std::string error;
  auto l5 = srv::NativeL5Controller::Start(s.loop, std::move(options), &error);
  ChildCheck(l5 != nullptr, "D: L5 starts: " + error);
  if (l5) {
    l5->WaitWriteGateDecided();
    const auto snap = l5->Snapshot();
    ChildCheck(snap.write_gate_decided && snap.write_gate_primary_open, "D: L5 decided the gate and opened the primary");
    ChildCheck(snap.pama_started >= 1 && snap.pama_ended >= 1, "D: PAMA's first reconciliation ran and ENDED before the gate decision");
    bool pama_reconciled = false;
    for (const auto& run : snap.runs) pama_reconciled = pama_reconciled || run.outcome == "reconciled";
    ChildCheck(pama_reconciled, "D: PAMA's first run reported good (reconciled)");
    ChildCheck(s.loop->PrimaryWritable(), "D: the primary is read_write after the gate");
    ChildCheck(s.loop->WriteGatePassEnded(), "D: L5 sealed the startup gate pass before signalling the decision (NEW, SU-1 round 5)");
    std::string results;
    for (const auto& [fs_uuid, code] : snap.write_gate_results) results += code + ",";
    std::printf("STARTUP gate_results=%s pama_ended=%llu\n", results.c_str(), static_cast<unsigned long long>(snap.pama_ended));
    l5->Stop();
  }
  return Finish(s);
}

// ---- E. ----
// SB_TXN_AUTHORITY_SYSTEM (SU-1 follow-on item 4, spec LIFE SB-MGA-TXN-AUTHORITY-CLASSES: local_system_transaction). An agent's durable
// transaction (a manual growth command: FCMA, then the L4 growth worker's transactions) is stamped system; a client's is local.
int ChildAuthorityClasses(const std::string& path) {
  Served s;
  if (!Serve(s, path)) return 1;
  srv::NativeL5Options options;
  options.database_path = path;
  options.timer_enabled = false;
  std::string error;
  auto l5 = srv::NativeL5Controller::Start(s.loop, std::move(options), &error);
  ChildCheck(l5 != nullptr, "E: L5 starts: " + error);
  if (!l5) return Finish(s);
  l5->WaitWriteGateDecided();
  ChildCheck(s.loop->PrimaryWritable(), "E: the primary is read_write after the gate");
  l5->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
  srv::NativeGrowthRunRecord grown;
  bool done = false;
  for (int i = 0; i < 1200 && !done; ++i) {
    for (const auto& r : l5->Snapshot().runs)
      if (r.trigger == "command" && !r.outcome.empty()) {
        grown = r;
        done = true;
      }
    if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  ChildCheck(done && grown.outcome == "grown" && grown.worker_txn_committed && grown.worker_txn_order != 0,
             "E: the manual growth command ran and its worker transaction committed: " + grown.outcome + " " + grown.code);
  // A client transaction under an ordinary principal.
  auto client = BeginRequest(NewId());
  client.identity.principal_uuid = NewId();
  const auto begun = s.loop->SubmitBeginWork(client).get();
  ChildCheck(begun.ok() && begun.begun_order != 0, "E: a client transaction began: " + Code(begun.error));
  srv::NativeLoopCompleteRequest commit;
  commit.owner_key = client.owner_key;
  commit.transaction_order = begun.begun_order;
  ChildCheck(s.loop->SubmitCompleteWork(commit).get().ok(), "E: the client transaction commits");
  std::printf("AUTH client_order=%llu worker_order=%llu\n", static_cast<unsigned long long>(begun.begun_order),
              static_cast<unsigned long long>(grown.worker_txn_order));
  l5->Stop();
  return Finish(s);
}

struct Run {
  int status = -1;
  std::vector<std::string> lines;
};
Run RunChild(const std::string& command) {
  Run out;
  FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  if (!pipe) return out;
  char buffer[4096];
  std::string line;
  while (std::fgets(buffer, sizeof buffer, pipe)) {
    line += buffer;
    if (!line.empty() && line.back() == '\n') {
      line.pop_back();
      out.lines.push_back(line);
      line.clear();
    }
  }
  const int raw = ::pclose(pipe);
  out.status = WIFEXITED(raw) ? WEXITSTATUS(raw) : 128 + WTERMSIG(raw);
  return out;
}
bool ChildPassed(const Run& run, st::ProofFinding& f, const std::string& rung) {
  bool ok = false;
  for (const auto& line : run.lines) {
    if (line.rfind("CHECK_FAIL", 0) == 0 || line.rfind("REFUSED", 0) == 0) f.Require(false, rung + " child: " + line);
    if (line == "CHILD_RESULT failures=0") ok = true;
  }
  f.Require(run.status == 0 && ok, rung + ": the child ran its scenario (status " + std::to_string(run.status) + ")");
  return ok && run.status == 0;
}
std::string FindLine(const Run& run, const std::string& prefix) {
  for (const auto& line : run.lines)
    if (line.rfind(prefix, 0) == 0) return line;
  return "";
}
}  // namespace

int main(int argc, char** argv) {
  if (argc >= 3) {
    const std::string mode = argv[1];
    if (mode == "--child-leave-active") return ChildLeaveActive(argv[2]);
    if (mode == "--child-adopt") return ChildAdopt(argv[2]);
    if (mode == "--child-gate") return ChildGate(argv[2]);
    if (mode == "--child-simulated") return ChildSimulated(argv[2]);
    if (mode == "--child-startup") return ChildStartupOrder(argv[2]);
    if (mode == "--child-authority") return ChildAuthorityClasses(argv[2]);
  }
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r2_write_gate page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r2_write_gate");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r2_write_gate page_size=%u failures=1\nFIRST_FAILING_LINE create %s\n", S, created.code.c_str());
    return 1;
  }
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (fs::current_path() / argv[0]).string();
  const auto work = fs::path(fixture.directory().string() + ".work");
  fs::create_directories(work);
  const auto copy = [&](const std::string& name) {
    const auto p = work / name;
    fs::copy_file(fixture.database_path(), p, fs::copy_options::overwrite_existing);
    return p;
  };
  const auto child = [&](const std::string& mode, const fs::path& p) { return RunChild("'" + self + "' " + mode + " '" + p.string() + "'"); };

  {  // A
    st::ProofFinding f;
    const auto p = copy("a.db");
    const auto left = child("--child-leave-active", p);
    ChildPassed(left, f, "A1");
    const auto active = Fields(FindLine(left, "ACTIVE "));
    const auto before = ReadAll(p);
    const auto adopted = child("--child-adopt", p);
    ChildPassed(adopted, f, "A2");
    const auto facts = Fields(FindLine(adopted, "ADOPT "));
    f.Require(facts.count("ran") && facts.at("ran") == "1" && facts.count("in_progress") && std::stoull(facts.at("in_progress")) >= 1 &&
                  facts.at("serving") == "serving",
              "A: the open adopted the crashed transaction IN PROGRESS and serves: " + FindLine(adopted, "ADOPT "));
    f.Require(active.count("order") && facts.count("next") && std::stoull(facts.at("next")) > std::stoull(active.at("order")),
              "A: Next is above the crashed transaction's number (it is never reused)");
    f.Require(ReadAll(p) == before, "A: the open and its clean close left the file byte-identical (nothing written, nothing dead-marked)");
    rep.Report("A open_no_deadmark", f);
  }
  {  // B
    st::ProofFinding f;
    const auto p = copy("b.db");
    ChildPassed(child("--child-gate", p), f, "B");
    rep.Report("B write gate refusals and open", f);
  }
  {  // C
    st::ProofFinding f;
    const auto p = copy("c.db");
    const auto before = ReadAll(p);
    ChildPassed(child("--child-simulated", p), f, "C");
    f.Require(ReadAll(p) == before, "C: simulated sessions and the refused agents wrote nothing (file byte-identical)");
    rep.Report("C simulated session and agent refusal", f);
  }
  {  // D
    st::ProofFinding f;
    const auto p = copy("d.db");
    const auto run = child("--child-startup", p);
    ChildPassed(run, f, "D");
    f.Require(FindLine(run, "STARTUP ").find("gate_results=read_write,") != std::string::npos, "D: the primary's gate result is read_write");
    rep.Report("D startup order (PAMA before the gate)", f);
  }
  {  // E
    st::ProofFinding f;
    const auto p = copy("e.db");
    const auto run = child("--child-authority", p);
    ChildPassed(run, f, "E1");
    const auto a = Fields(FindLine(run, "AUTH "));
    const auto view = scratchbird::tests::offline::ReadFile(p, S);
    const auto class_of = [&](u64 order, bool header) -> int {
      if (header) {
        const auto h = view.headers.find(order);
        return h == view.headers.end() ? -1 : static_cast<int>(h->second.authority);
      }
      const auto w = view.words.find(order);
      return w == view.words.end() ? -1 : static_cast<int>(w->second.authority);
    };
    const int kLocal = static_cast<int>(pg::TipAuthorityClass::local), kSystem = static_cast<int>(pg::TipAuthorityClass::system);
    const bool have = a.count("client_order") && a.count("worker_order");
    f.Require(have, "E: the child reported both orders: " + FindLine(run, "AUTH "));
    if (have) {
      const u64 client = std::stoull(a.at("client_order")), worker = std::stoull(a.at("worker_order"));
      f.Require(class_of(worker, true) == kSystem && class_of(worker, false) == kSystem,
                "E: the agent's worker transaction is system in its header and its state word");
      f.Require(class_of(client, true) == kLocal && class_of(client, false) == kLocal, "E: the client's transaction is local in both");
      f.Require(class_of(1, true) == kLocal, "E: the construction transaction (1) stays local");
      unsigned system_count = 0, mismatches = 0;
      for (const auto& [order, h] : view.headers) {
        if (h.authority == pg::TipAuthorityClass::system) ++system_count;
        if (class_of(order, false) != -1 && class_of(order, false) != static_cast<int>(h.authority)) ++mismatches;
      }
      f.Require(mismatches == 0, "E: every state word carries its header's class: mismatches=" + std::to_string(mismatches));
      std::printf("AUTHORITY system_headers=%u headers=%zu\n", system_count, view.headers.size());
    }
    const auto reopened = child("--child-adopt", p);
    ChildPassed(reopened, f, "E2");
    const auto facts = Fields(FindLine(reopened, "ADOPT "));
    f.Require(facts.count("ran") && facts.at("ran") == "1" && facts.at("serving") == "serving",
              "E: a file holding system transactions reopens (adopt and verification admit it): " + FindLine(reopened, "ADOPT "));
    rep.Report("E authority classes (agent system, client local)", f);
  }
  std::error_code ec;
  fs::remove_all(work, ec);
  return rep.Finish("r2_write_gate", S, fixture);
}
