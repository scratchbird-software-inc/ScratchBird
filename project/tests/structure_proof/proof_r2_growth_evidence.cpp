// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R2_GROWTH_EVIDENCE (audit P3/P4; durable-writers design 3.2; tests.md E1-E7; replaces U.1 and U.3 of proof_r2_growth_agents_unbuilt).
//
// The GROWTH EVIDENCE of the real agent frame, at one page size S (registered at every size): the L4 worker's two-transaction flow writes typed entries into the audit
// chain through its OWN management port. Each scenario is its own serving child (`proof_r2_growth_agents_child ev_*`) on its own copy of a production-created
// database; the DURABLE assertions are made here, from the FILE, by the independent raw oracle in a NEW process (tests/support/native_audit_oracle.hpp: its own layout parse,
// hash chain and Merkle recompute, and its own reading of the transaction inventory), and are compared with the production verifier + the production TIP resolver.
//   ev_ok            E1: {growth_requested (txn A), seal A, growth_completed (txn B), seal B} in that order, both transactions committed, identities and payload as designed.
//   ev_refused       E2: grower refusals write requested + refused (growth_error numeric = the exact code); the recommend-only refusal decided by FCMA writes ONE entry in ONE txn.
//   ev_fail_request  E3: the requested append fails -> the growth does NOT run; the chain latches failed and a later run is refused fail-closed.
//   ev_fail_seal     E3: the seal of transaction A fails -> A is not committed, the growth does NOT run.
//   ev_after_effect  E4: the outcome append fails after the effect -> the effect stands, an EVIDENCE GAP (typed, degraded), REQUESTED_NO_OUTCOME reported by the verifier.
//   ev_noaction      E5: a no-action FCMA run and a PAMA reconciliation write nothing.
//   ev_crash         the process is killed after transaction A committed: requested + seal without an outcome, A committed, reported as such; the file reopens.
//   ev_full          a nearly full file: the evidence crosses a chain page boundary FROM THE RESERVE; all four entries are durable.
//   ev_cancel        E6: the cancel before page zero: {requested, seal, refused(cancelled), seal}.
//   ev_user_race     a user-style append (loop/user sink) races the growth: ordinals unique and gapless, the worker's order preserved.
// Limits stated plainly: the oracle reads the transaction inventory with the engine's own chain decoders (shared code); the commit-refused variant of E3 (the loop's
// commit failing) is not driven because the child has no loop transaction seam (the seal-failure variant covers "A not committed, growth not run").
// The proof ends with the single-file assertion.

#include "growth_proof_main.hpp"
#include "native_audit_rig.hpp"
#include "audit_txn_resolver.hpp"
#include "native_offline_file_reader.hpp"

#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace au = scratchbird::tests::audit;
namespace off = scratchbird::tests::offline;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

struct ChildRun {
  int status = -1;
  bool signaled = false;
  int signal_number = 0;
  std::vector<std::string> lines;
};
ChildRun RunChild(const std::string& command) {
  ChildRun run;
  FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  if (!pipe) return run;
  char buffer[4096];
  std::string pending;
  while (std::fgets(buffer, sizeof buffer, pipe)) {
    pending += buffer;
    std::size_t nl;
    while ((nl = pending.find('\n')) != std::string::npos) {
      run.lines.push_back(pending.substr(0, nl));
      pending.erase(0, nl + 1);
    }
  }
  if (!pending.empty()) run.lines.push_back(pending);
  const int rc = ::pclose(pipe);
  run.status = WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
  // popen runs the command through sh; a child killed by a signal ends the shell with 128 + n
  if (WIFEXITED(rc) && WEXITSTATUS(rc) > 128) {
    run.signaled = true;
    run.signal_number = WEXITSTATUS(rc) - 128;
  }
  if (WIFSIGNALED(rc)) {
    run.signaled = true;
    run.signal_number = WTERMSIG(rc);
  }
  return run;
}
std::string Field(const std::string& line, const std::string& key) {
  const auto at = line.find(" " + key + "=");
  if (at == std::string::npos) return {};
  const auto start = at + key.size() + 2;
  const auto end = line.find(' ', start);
  return line.substr(start, end == std::string::npos ? std::string::npos : end - start);
}
std::string FindLine(const ChildRun& run, const std::string& tag) {
  for (const auto& line : run.lines)
    if (line.rfind("PROOF " + tag + " ", 0) == 0) return line;
  return {};
}
u64 Num(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 10); }
const std::string kNilHex(32, '0');

// What the oracle said about transaction classes, mapped by THIS file's own table (independent of the engine's resolver).
pg::AuditTxnClass OracleClass(const std::string& state) {
  if (state == "committed" || state == "archived") return pg::AuditTxnClass::committed;
  if (state == "rolled_back" || state == "dead") return pg::AuditTxnClass::rolled_back;
  if (state == "absent" || state == "unused" || state.empty()) return pg::AuditTxnClass::unknown;
  return pg::AuditTxnClass::in_flight;
}

struct Evidence {
  au::OracleRun oracle;
  pg::AuditVerifyReport report;
  bool verified = false;
  std::map<u64, pg::AuditTxnClass> production_class;  // ordinal -> class by the production resolver
  u64 requested_no_outcome = 0;
  u64 page_zero_total = 0;
  std::map<std::string, std::string> session_principal;  // session uuid hex -> principal hex (the ledger's)
};
std::string Hex16(const scratchbird::core::platform::Uuid& u) { return au::Hex(u.bytes.data(), 16); }

// The oracle in a NEW process + the production verifier with the production TIP resolver, over the file a child left (the child is gone: the file is ours again).
Evidence Read(const std::string& self, const fs::path& db, u32 S) {
  Evidence out;
  out.oracle = au::RunOracleInNewProcess(self, db, S);
  for (auto& e : out.oracle.entry_list) {
    const auto it = out.oracle.txns.find(e.order);
    if (it != out.oracle.txns.end()) e.tip_state = it->second.state;
  }
  const auto view = off::ReadInventory(db, S);
  out.page_zero_total = view.zero.record->total_pages;
  for (const auto& record : view.ledger)
    if (const auto* session = std::get_if<pg::LedgerSessionRecord>(&record.body)) out.session_principal[Hex16(record.record_uuid)] = Hex16(session->principal_uuid);
  if (!out.oracle.ran || !out.oracle.error.empty() || out.oracle.first_page == 0) return out;
  off::PreadSink sink(db);
  if (!sink.open()) return out;
  const auto resolver = pg::TipAuditTxnResolver::From(view.words, view.headers);
  pg::AuditChainBinding binding;
  binding.database_uuid = view.zero.record->bootstrap.database_uuid;
  binding.filespace_uuid = view.zero.record->bootstrap.filespace_uuid;
  binding.page_size_profile_uuid = view.zero.record->bootstrap.page_size_profile_uuid;
  binding.chain_uuid = au::UuidFromHex(out.oracle.chain_hex);
  binding.first_page = out.oracle.first_page;
  binding.read_only_database = true;
  if (!out.oracle.entry_list.empty()) binding.anchor_genesis_hash = au::HashFromHex(out.oracle.entry_list.front().hash);
  pg::AuditVerifyOptions options;
  options.resolver = &resolver;
  options.require_seals = true;
  options.collect_entries = true;
  out.report = pg::VerifyAuditChain(sink, binding, options);
  out.verified = true;
  for (const auto& e : out.report.entries) out.production_class[e.ordinal] = e.txn_class;
  for (const auto& f : out.report.findings)
    if (f.code == pg::AuditChainCode::info_requested_no_outcome) ++out.requested_no_outcome;
  return out;
}
// The entries of kind K in ordinal order.
std::vector<const au::OracleRun::Entry*> OfKind(const Evidence& ev, unsigned kind) {
  std::vector<const au::OracleRun::Entry*> v;
  for (const auto& e : ev.oracle.entry_list)
    if (e.kind == kind) v.push_back(&e);
  return v;
}
const au::OracleRun::Entry* At(const Evidence& ev, u64 ordinal) {
  for (const auto& e : ev.oracle.entry_list)
    if (e.ordinal == ordinal) return &e;
  return nullptr;
}
std::string ClassName(pg::AuditTxnClass c) { return std::string(pg::AuditTxnClassName(c)); }
// The verifier's first error and every finding, for a failing message.
std::string Describe(const pg::AuditVerifyReport& r) {
  std::string out = "first_error=" + std::string(pg::AuditChainCodeString(r.first_error)) + " findings:";
  for (const auto& f : r.findings) out += " [" + std::string(pg::AuditChainCodeString(f.code)) + " ordinal " + std::to_string(f.ordinal) + " page " + std::to_string(f.page) + "]";
  return out;
}

// The oracle's and the production resolver's class agree for EVERY entry that cites a transaction.
void RequireClassesAgree(st::ProofFinding& f, const Evidence& ev, const std::string& what) {
  unsigned compared = 0;
  bool agree = true;
  for (const auto& e : ev.oracle.entry_list) {
    if (e.txn == kNilHex) continue;
    const auto expected = OracleClass(e.tip_state);
    const auto found = ev.production_class.find(e.ordinal);
    if (found == ev.production_class.end() || found->second != expected) {
      agree = false;
      f.Note(what + ": class disagreement at ordinal " + std::to_string(e.ordinal) + " oracle=" + ClassName(expected) + " production=" +
             (found == ev.production_class.end() ? std::string("absent") : ClassName(found->second)));
    }
    ++compared;
  }
  f.Require(ev.verified && agree && compared > 0, what + ": the production TIP resolver and the oracle's own TIP reading classify the same entries the same way (" + std::to_string(compared) + " compared)");
}

// The packed word 0 of a growth entry (native_agent_evidence::Word0).
u64 TriggerOf(u64 w) { return w & 0xff; }
u64 OutcomeOf(u64 w) { return (w >> 16) & 0xff; }
u64 GrowthErrorOf(u64 w) { return (w >> 24) & 0xffff; }
u64 AgentCodeOf(u64 w) { return (w >> 40) & 0xffff; }
std::string GrowthCode(u64 n) { return std::string(pg::GrowthErrorCode(static_cast<pg::GrowthError>(n))); }
}  // namespace

int main(int argc, char** argv) {
  if (const int child = au::OracleChildMain(argc, argv); child >= 0) return child;
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} --serving-bin PATH --child-bin PATH\n");
    return 2;
  }
  const std::string serving_bin = st::ProofServingBinFromArguments(argc, argv);
  std::string child_bin;
  for (int i = 1; i + 1 < argc; ++i)
    if (std::string(argv[i]) == "--child-bin") child_bin = argv[i + 1];
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (fs::current_path() / argv[0]).string();
  std::printf("PROOF r2_growth_evidence page_size=%u%s\n", S, S == 4096 ? " (tentative size)" : "");
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r2_growth_evidence");
  const u64 T0 = 2 * gr::MemberTotal(S) + gr::NativeResourceContentPages(S);  // OLD 2 * SmallTotal(S) (2026-12-15: twice the old room plus ONE pack extent)
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("A.1 FAIL create refused: %s %s\n", created.code.c_str(), created.detail.c_str());
    return rep.Finish("r2_growth_evidence", S, fixture) | 1;
  }
  st::ProofFinding head;
  head.Require(!child_bin.empty() && fs::exists(child_bin), "A.1 --child-bin names the serving child");
  head.Require(!serving_bin.empty(), "A.1 --serving-bin names the serving binary (the reopen check)");
  rep.Report("A.1 inputs", head);
  if (!head.ok) return rep.Finish("r2_growth_evidence", S, fixture) | 1;
  const u64 increment = pg::GrowthIncrementPagesForBytes(S);

  // Runs one scenario on its own copy; returns the child's output and leaves the copy for the caller to read.
  const auto run_scenario = [&](const std::string& scenario, st::ProofFinding& f, fs::path* copy_out, bool expect_kill = false) {
    const fs::path copy = fixture.CopyDatabaseTo("scenario_" + scenario + ".sbdb");
    *copy_out = copy;
    auto run = RunChild("'" + child_bin + "' " + scenario + " '" + copy.string() + "'");
    std::string result_line;
    for (const auto& line : run.lines) {
      if (line.rfind("CHECK_FAIL ", 0) == 0) f.Require(false, scenario + ": " + line.substr(11));
      if (line.rfind("CHILD_RESULT", 0) == 0) result_line = line;
      if (line.rfind("PROOF ", 0) == 0) f.Note(scenario + ": " + line.substr(6, 220));
      if (line.rfind("REFUSED", 0) == 0) f.Require(false, scenario + ": the serving open was refused: " + line);
    }
    if (expect_kill) {
      f.Require(run.signaled && run.signal_number == 9 && result_line.empty(), scenario + ": the child was killed (SIGKILL) inside the run: status " + std::to_string(run.status));
    } else {
      f.Require(!result_line.empty() && result_line.find("failures=0") != std::string::npos && run.status == 0,
                scenario + ": the child finished clean (status " + std::to_string(run.status) + "): " + result_line);
    }
    return run;
  };
  const auto reopen_ok = [&](const fs::path& copy, st::ProofFinding& f, const std::string& scenario) {
    const auto reopened = RunChild("'" + serving_bin + "' serve '" + copy.string() + "'");
    const std::string first = reopened.lines.empty() ? std::string() : reopened.lines.front();
    f.Require(reopened.status == 0 && first.rfind("SERVING state=serving ", 0) == 0, scenario + ": the production serving open in a new process accepts the file: " + first);
  };
  const auto clean_oracle = [&](st::ProofFinding& f, const Evidence& ev, const std::string& scenario) {
    f.Require(ev.oracle.ran && ev.oracle.error.empty(), scenario + ": the independent oracle (new process) accepts the chain (hash links, Merkle roots, ordinals): " + ev.oracle.error);
    f.Require(ev.verified && ev.report.walk.ok(), scenario + ": the production verifier walks the chain");
  };
  const auto cleanup = [&](const fs::path& copy) {
    std::error_code ec;
    fs::remove(copy, ec);
  };

  // ============================================================= E1 ev_ok
  {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario("ev_ok", f, &copy);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, "E1");
    const auto line = FindLine(run, "evrun");
    const auto fcma = FindLine(run, "agents_fcma"), l5 = FindLine(run, "agents_l5"), pama = FindLine(run, "agents_pama");
    const u64 ra = Num(Field(line, "req_ord")), sa = Num(Field(line, "seal_a")), oo = Num(Field(line, "out_ord")), sb = Num(Field(line, "seal_b"));
    f.Require(ra != 0 && sa == ra + 1 && oo == sa + 1 && sb == oo + 1, "E1: the four entries are consecutive ordinals requested < seal A < outcome < seal B (genesis is ordinal 0)");
    const auto* req = At(ev, ra);
    const auto* seal_a = At(ev, sa);
    const auto* out = At(ev, oo);
    const auto* seal_b = At(ev, sb);
    f.Require(req && seal_a && out && seal_b, "E1: the oracle finds all four entries in the file");
    f.Require(ev.oracle.entries == sb + 1, "E1: nothing else was written for the run: the chain ends at seal B (" + std::to_string(ev.oracle.entries) + " entries)");
    if (req && seal_a && out && seal_b) {
      f.Require(req->kind == 17 && seal_a->kind == 2 && out->kind == 18 && seal_b->kind == 2, "E1: kinds growth_requested, commit_seal, growth_completed, commit_seal");
      const std::string txn_a = Field(line, "txn_a_uuid"), txn_b = Field(line, "txn_b_uuid"), session = Field(line, "session");
      f.Require(req->txn == txn_a && seal_a->txn == txn_a && out->txn == txn_b && seal_b->txn == txn_b && txn_a != txn_b,
                "E1: A's two entries cite transaction A, B's two cite transaction B (UUIDs from the run, found in the file)");
      f.Require(req->order == Num(Field(line, "txn_a")) && out->order == Num(Field(line, "txn_b")) && out->order > req->order, "E1: the transaction orders are the run's and B begins after A");
      f.Require(req->session == session && out->session == session, "E1: both transactions belong to one internal session");
      const std::string fcma_principal = Field(fcma, "principal");
      // OLD: every entry carried FCMA's principal (the worker had no principal of its own: U.4). NEW (P4a, SB_AGENT_WORKER_TYPE_BINDING): the worker's OWN
      // principal, found by UUID through the binding row that targets the worker type's constant.
      const auto worker = FindLine(run, "agents_growth_worker");
      const std::string worker_principal = Field(worker, "principal");
      f.Require(!worker_principal.empty() && worker_principal != kNilHex && worker_principal != fcma_principal && req->principal == worker_principal &&
                    out->principal == worker_principal && seal_a->principal == worker_principal,
                "E1: every entry carries the L4 growth worker's OWN principal found by UUID (not FCMA's)");
      {
        bool l5_used = false;
        for (const auto& [session_hex, principal_hex] : ev.session_principal) l5_used = l5_used || principal_hex == Field(l5, "principal");
        f.Require(!l5_used, "E1 (P2): no session record in the file (read from the ledger) carries L5's principal: the agents' sessions use their own types' principals");
      }
      f.Require(Field(l5, "principal") != fcma_principal && Field(pama, "principal") != fcma_principal && Field(l5, "principal") != Field(pama, "principal"),
                "E1: L5, FCMA and PAMA principals are three different principals");
      // OLD: nil agent type (the worker had no constant). NEW (P4a): the worker type's constant 33.
      f.Require(req->agent_type != kNilHex && req->agent_type == Field(worker, "type") && out->agent_type == req->agent_type,
                "E1: the entry's agent type is the growth worker type's catalog constant");
      f.Require(req->instance == Field(line, "instance") && out->instance == Field(line, "instance") && req->instance != kNilHex, "E1: the agent instance UUID is the worker's");
      f.Require(req->run == Field(line, "request") && out->run == req->run && req->run != kNilHex, "E1: the run UUID is the growth request UUID, the same on the request and the outcome");
      f.Require(req->subject == Field(line, "filespace") && out->subject == req->subject, "E1: subject A is the filespace UUID");
      const u64 T0e = Num(Field(line, "old_total")), T1e = Num(Field(line, "new_total"));
      f.Require(T0e == T0 && T1e == T0 + increment, "E1: the run grew the file by the policy increment (" + std::to_string(increment) + " pages)");
      f.Require(req->payload[7] == T0e && req->payload[5] == increment && out->payload[7] == T0e && out->payload[8] == T1e && out->payload[6] == increment,
                "E1: payload words: the request carries T0 and the requested pages; the outcome carries T0, T1 and the pages granted");
      f.Require(ev.page_zero_total == T1e, "E1: page zero's published total (read from the file) is T1: the outcome entry is true");
      f.Require(OutcomeOf(out->payload[0]) == 1 && out->outcome == 1 && GrowthErrorOf(out->payload[0]) == 0 && TriggerOf(req->payload[0]) == 5,
                "E1: outcome id grown, growth_error none, trigger command");
      f.Require(seal_a->payload[0] == 1 && seal_a->payload[1] == ra && seal_a->payload[2] == ra && seal_b->payload[0] == 1 && seal_b->payload[1] == oo && seal_b->payload[2] == oo,
                "E1: each seal summarises its transaction's entries: count 1, first = last ordinal");
      f.Require(ev.session_principal.count(session) && ev.session_principal.at(session) == worker_principal, "E1: the session LEDGER record's principal (read from the file) equals the entries' principal");
      const auto ta = ev.oracle.txns.find(req->order), tb = ev.oracle.txns.find(out->order);
      f.Require(ta != ev.oracle.txns.end() && tb != ev.oracle.txns.end() && ta->second.state == "committed" && tb->second.state == "committed" &&
                    ta->second.uuid == txn_a && tb->second.uuid == txn_b,
                "E1: BOTH transactions are committed per the oracle's own TIP reading, and the header UUIDs match the entries");
      f.Require(ev.report.first_error == pg::AuditChainCode::none && ev.requested_no_outcome == 0, "E1: the production verifier (seals required, TIP resolver) is clean: no requested-without-outcome: " + Describe(ev.report));
    }
    RequireClassesAgree(f, ev, "E1");
    reopen_ok(copy, f, "ev_ok");
    rep.Report("E1 ev_ok: growth through the real agents writes requested, seal, outcome, seal", f);
    cleanup(copy);
  }

  // ============================================================= E2 ev_refused
  {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario("ev_refused", f, &copy);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, "E2");
    // sequence: host_guard (4 entries), at_maximum (4), growth_disabled (2: ONE refused entry + its seal), action_too_large (4)
    struct Case { const char* name; const char* code; bool single; };
    const Case cases[] = {{"host_guard", "STORAGE.GROWTH.HOST_SPACE_GUARD", false}, {"at_maximum", "STORAGE.GROWTH.AT_MAXIMUM", false},
                          {"growth_disabled", "FILESPACE_AGENT.ACTION_RECOMMEND_ONLY", true}, {"action_too_large", "STORAGE.GROWTH.ACTION_TOO_LARGE", false}};
    u64 next = 1;
    for (const auto& c : cases) {
      const auto line = FindLine(run, std::string("evrefusal_") + c.name);
      const auto counts = FindLine(run, std::string("evrefusal_chain_") + c.name);
      const u64 added = Num(Field(counts, "entries_after")) - Num(Field(counts, "entries_before"));
      f.Require(added == (c.single ? 2u : 4u), std::string("E2 ") + c.name + ": " + (c.single ? "ONE refused entry + its seal (a refusal before any effect)" : "requested + seal + refused + seal") + ", added " + std::to_string(added));
      const auto* first = At(ev, next);
      f.Require(first != nullptr, std::string("E2 ") + c.name + ": the entries are in the file");
      if (!first) continue;
      if (c.single) {
        const auto* seal = At(ev, next + 1);
        f.Require(first->kind == 19 && seal && seal->kind == 2 && first->txn == seal->txn && first->outcome == 2 && AgentCodeOf(first->payload[0]) == 7,
                  std::string("E2 ") + c.name + ": growth_refused (outcome refused, agent code recommend-only) + seal in ONE transaction");
        const std::string fcma_principal = Field(FindLine(run, "agents_fcma"), "principal");
        f.Require(!fcma_principal.empty() && first->principal == fcma_principal && seal->principal == fcma_principal && first->agent_type != kNilHex,
                  "E2 growth_disabled: the refusal is FCMA's OWN: its principal and its catalog agent-type constant (filespace_capacity_manager) are on the entry");
        const auto t = ev.oracle.txns.find(first->order);
        f.Require(t != ev.oracle.txns.end() && t->second.state == "committed", std::string("E2 ") + c.name + ": its transaction committed");
        f.Require(ev.session_principal.count(first->session) && ev.session_principal.at(first->session) == fcma_principal,
                  std::string("E2 (P2) ") + c.name + ": the session LEDGER record of FCMA's own refusal carries FCMA's principal");
        next += 2;
      } else {
        const auto* seal_a = At(ev, next + 1);
        const auto* refused = At(ev, next + 2);
        const auto* seal_b = At(ev, next + 3);
        f.Require(first->kind == 17 && seal_a && seal_a->kind == 2 && refused && refused->kind == 19 && seal_b && seal_b->kind == 2, std::string("E2 ") + c.name + ": kinds requested, seal, refused, seal");
        if (refused)
          f.Require(refused->outcome == 2 && OutcomeOf(refused->payload[0]) == 2 && GrowthCode(GrowthErrorOf(refused->payload[0])) == c.code,
                    std::string("E2 ") + c.name + ": the refused entry's numeric growth_error is the exact code " + c.code + " (got " + (refused ? GrowthCode(GrowthErrorOf(refused->payload[0])) : "?") + ")");
        if (first && refused) {
          const auto ta = ev.oracle.txns.find(first->order), tb = ev.oracle.txns.find(refused->order);
          f.Require(ta != ev.oracle.txns.end() && tb != ev.oracle.txns.end() && ta->second.state == "committed" && tb->second.state == "committed",
                    std::string("E2 ") + c.name + ": both transactions committed (a refusal's outcome is evidence)");
        }
        next += 4;
      }
    }
    f.Require(ev.oracle.entries == next, "E2: nothing else was written: " + std::to_string(ev.oracle.entries) + " entries");
    f.Require(ev.page_zero_total == T0, "E2: no refusal changed page zero's total");
    RequireClassesAgree(f, ev, "E2");
    reopen_ok(copy, f, "ev_refused");
    rep.Report("E2 ev_refused: refusals are evidence, one distinct cause each", f);
    cleanup(copy);
  }

  // ============================================================= E3 ev_fail_request / ev_fail_seal
  for (const std::string scenario : {"ev_fail_request", "ev_fail_seal"}) {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario(scenario, f, &copy);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, scenario);
    const bool seal_variant = scenario == "ev_fail_seal";
    const auto state = FindLine(run, "evfail_state");
    f.Require(Num(Field(state, "page_zero_total")) == T0 && ev.page_zero_total == T0, scenario + ": the growth did NOT run: page zero's total (read from the file) is unchanged");
    if (seal_variant) {
      const auto requested = OfKind(ev, 17);
      f.Require(requested.size() == 1 && ev.oracle.entries == 2, scenario + ": the requested entry exists in the chain and nothing after it (the seal failed): " + std::to_string(ev.oracle.entries) + " entries");
      if (requested.size() == 1) {
        const auto t = ev.oracle.txns.find(requested[0]->order);
        f.Require(t != ev.oracle.txns.end() && t->second.state != "committed" && OracleClass(t->second.state) != pg::AuditTxnClass::committed,
                  scenario + ": the requested entry is NOT cited by a committed transaction (state " + (t == ev.oracle.txns.end() ? std::string("absent") : t->second.state) + "): shown, never hidden");
      }
      f.Require(ev.requested_no_outcome == 1, scenario + ": the production verifier reports REQUESTED_NO_OUTCOME for it (information)");
    } else {
      f.Require(ev.oracle.entries == 1, scenario + ": the failed append left nothing in the chain (only genesis)");
      f.Require(ev.requested_no_outcome == 0, scenario + ": no request, no outcome gap");
    }
    RequireClassesAgree(f, ev, scenario);
    reopen_ok(copy, f, scenario);
    rep.Report("E3 " + scenario + ": the growth does not run when the requested evidence cannot be committed (fail-closed after)", f);
    cleanup(copy);
  }

  // ============================================================= E4 ev_after_effect
  {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario("ev_after_effect", f, &copy);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, "E4");
    const auto state = FindLine(run, "evfail_state");
    f.Require(ev.page_zero_total == T0 + increment, "E4: the effect STANDS: page zero's total grew by the increment (read from the file)");
    f.Require(Field(state, "degraded") == "1" && Field(state, "gaps") == "1", "E4: the agent flagged itself degraded with one evidence gap");
    const auto requested = OfKind(ev, 17);
    f.Require(requested.size() == 1 && OfKind(ev, 18).empty() && OfKind(ev, 19).empty() && OfKind(ev, 20).empty(), "E4: requested without any outcome entry");
    if (requested.size() == 1) {
      const auto t = ev.oracle.txns.find(requested[0]->order);
      f.Require(t != ev.oracle.txns.end() && t->second.state == "committed", "E4: the request transaction A is committed");
    }
    f.Require(ev.requested_no_outcome == 1, "E4: the production verifier reports REQUESTED_NO_OUTCOME (information, not corruption)");
    f.Require(ev.report.first_error == pg::AuditChainCode::none, "E4: the chain itself is clean: " + Describe(ev.report));
    RequireClassesAgree(f, ev, "E4");
    reopen_ok(copy, f, "ev_after_effect");
    rep.Report("E4 ev_after_effect: an outcome that cannot be written after the effect is a typed evidence gap", f);
    cleanup(copy);
  }

  // ============================================================= E5 ev_noaction
  {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario("ev_noaction", f, &copy);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, "E5");
    const auto chain = FindLine(run, "evnoaction_chain");
    f.Require(ev.oracle.entries == 1 && Num(Field(chain, "entries_after")) == 1, "E5: no-action runs wrote no entry: the chain is still only the genesis entry");
    f.Require(ev.page_zero_total == T0, "E5: nothing grew");
    reopen_ok(copy, f, "ev_noaction");
    rep.Report("E5 ev_noaction: nothing to do writes nothing", f);
    cleanup(copy);
  }

  // ============================================================= crash after transaction A committed
  {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario("ev_crash", f, &copy, true);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, "crash");
    const auto requested = OfKind(ev, 17);
    f.Require(requested.size() == 1 && ev.oracle.entries == 3, "crash: requested + seal A are durable and nothing else: " + std::to_string(ev.oracle.entries) + " entries");
    if (requested.size() == 1) {
      const auto t = ev.oracle.txns.find(requested[0]->order);
      f.Require(t != ev.oracle.txns.end() && t->second.state == "committed", "crash: transaction A is committed per the oracle's TIP reading");
      const auto seal = At(ev, requested[0]->ordinal + 1);
      f.Require(seal && seal->kind == 2 && seal->txn == requested[0]->txn, "crash: the seal of A precedes the commit and is durable");
    }
    f.Require(ev.page_zero_total == T0, "crash: the growth did not run: page zero's total is unchanged");
    f.Require(ev.requested_no_outcome == 1, "crash: the production verifier reports the request with no outcome (information)");
    RequireClassesAgree(f, ev, "crash");
    f.Require(!FindLine(run, "crash_point").empty(), "crash: the child reported the crash point (transaction A committed)");
    reopen_ok(copy, f, "ev_crash");
    rep.Report("ev_crash: a growth killed after its request committed leaves requested without outcome, reported as such", f);
    cleanup(copy);
  }

  // ============================================================= nearly full file: the reserve
  {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario("ev_full", f, &copy);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, "full");
    const auto before = FindLine(run, "full_before"), after = FindLine(run, "full_after"), line = FindLine(run, "evfull");
    f.Require(Num(Field(after, "chain_pages")) > Num(Field(before, "chain_pages")) && ev.oracle.pages >= Num(Field(after, "chain_pages")),
              "full: the chain crossed a page boundary while the file was full; the oracle counts at least that many chain pages in the file (later automatic runs may add more)");
    const u64 ra = Num(Field(line, "req_ord"));
    const auto* req = At(ev, ra);
    const auto* seal_a = At(ev, ra + 1);
    const auto* out = At(ev, ra + 2);
    const auto* seal_b = At(ev, ra + 3);
    f.Require(req && seal_a && out && seal_b && req->kind == 17 && seal_a->kind == 2 && out->kind == 18 && seal_b->kind == 2 && ev.oracle.entries >= ra + 4,
              "full: all four evidence entries are durable, across the page boundary, in order (req_ord " + std::to_string(ra) + ", oracle entries (>= req_ord + 4) " + std::to_string(ev.oracle.entries) +
                  ", kinds " + std::to_string(req ? req->kind : 0) + "," + std::to_string(seal_a ? seal_a->kind : 0) + "," + std::to_string(out ? out->kind : 0) + "," + std::to_string(seal_b ? seal_b->kind : 0) + ")");
    f.Require(ev.page_zero_total >= Num(Field(line, "new_total")) && Num(Field(line, "new_total")) > T0,
              "full: the first growth run completed and page zero's total (read from the file) is at least its new total (a later automatic emergency run may grow it again)");
    f.Require(Num(Field(before, "free")) <= Num(Field(before, "reserve")),
              "full: the file was nearly full when the evidence was written: free pages " + Field(before, "free") + " <= reserve " + Field(before, "reserve") + " (the chain page came from the reserve)");
    RequireClassesAgree(f, ev, "full");
    reopen_ok(copy, f, "ev_full");
    rep.Report("ev_full: evidence is writable on a nearly full file (the chain page comes from the reserve)", f);
    cleanup(copy);
  }

  // ============================================================= E6 ev_cancel
  {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario("ev_cancel", f, &copy);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, "E6");
    const auto line = FindLine(run, "evcancel");
    const u64 ra = Num(Field(line, "req_ord"));
    const auto* req = At(ev, ra);
    const auto* refused = At(ev, ra + 2);
    f.Require(req && refused && req->kind == 17 && refused->kind == 19 && refused->outcome == 3 && OutcomeOf(refused->payload[0]) == 3 &&
                  GrowthCode(GrowthErrorOf(refused->payload[0])) == "STORAGE.GROWTH.CANCELLED",
              "E6: {requested, seal, refused(outcome cancelled, growth_error = STORAGE.GROWTH.CANCELLED), seal}");
    f.Require(ev.page_zero_total == T0, "E6: the cancel before page zero grew nothing");
    RequireClassesAgree(f, ev, "E6");
    reopen_ok(copy, f, "ev_cancel");
    rep.Report("E6 ev_cancel: a cancel before page zero is evidence and grows nothing", f);
    cleanup(copy);
  }

  // ============================================================= user-path append racing a growth
  {
    st::ProofFinding f;
    fs::path copy;
    const auto run = run_scenario("ev_user_race", f, &copy);
    const auto ev = Read(self, copy, S);
    clean_oracle(f, ev, "race");
    const auto worker = FindLine(run, "evrace");
    const u64 ra = Num(Field(worker, "req_ord")), sa = Num(Field(worker, "seal_a")), oo = Num(Field(worker, "out_ord")), sb = Num(Field(worker, "seal_b"));
    const auto users = FindLine(run, "evrace_user");
    std::vector<u64> user_ordinals;
    {
      const auto list = Field(users, "ordinals");
      std::size_t at = 0;
      while (at < list.size()) {
        user_ordinals.push_back(std::strtoull(list.c_str() + at, nullptr, 10));
        const auto comma = list.find(',', at);
        if (comma == std::string::npos) break;
        at = comma + 1;
      }
    }
    f.Require(user_ordinals.size() == 6, "race: six user-style appends succeeded while the worker held its transaction open");
    std::set<u64> unique(user_ordinals.begin(), user_ordinals.end());
    f.Require(unique.size() == user_ordinals.size(), "race: the user ordinals are unique");
    bool between = !user_ordinals.empty();
    for (auto o : user_ordinals) between = between && o > sa && o < oo;
    f.Require(ra != 0 && sa == ra + 1 && oo > sa && sb == oo + 1 && between, "race: the worker's entries keep their order (requested < seal A < [user entries] < outcome < seal B)");
    for (std::size_t i = 0; i < user_ordinals.size(); ++i) {
      const auto* e = At(ev, user_ordinals[i]);
      f.Require(e && e->kind == 6 && e->payload[0] == 0xAB0000 + i, "race: the user-path entry " + std::to_string(i) + " is durable with its payload");
    }
    f.Require(ev.oracle.entries == sb + 1, "race: ordinals are gap-free (the oracle's walk: " + std::to_string(ev.oracle.entries) + " entries, last worker ordinal " + std::to_string(sb) + ")");
    RequireClassesAgree(f, ev, "race");
    reopen_ok(copy, f, "ev_user_race");
    rep.Report("ev_user_race: a user-style append races a growth through the one chain authority", f);
    cleanup(copy);
  }
  return rep.Finish("r2_growth_evidence", S, fixture);
}
