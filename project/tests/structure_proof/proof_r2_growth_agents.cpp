// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R2_GROWTH_AGENTS (native growth S9/S10, owner 2026-12-04; tests.md groups F, G; plan 2027-01-25-growth-agents/plan.md).
//
// The agent half of native file growth at one page size S (registered at every size by sb_add_structure_proof): the REAL agent frame (L5 + FCMA + PAMA + the L4
// growth worker, all threads of the serving process) against a production-created database served by the production open. Each scenario is its own serving
// child process (the process gate binds a process after one open) on its own copy of the database:
//   lowwater        F1/G1: user allocations cross the PAMA low-water mark, the agents grow the file by the policy increment ON AN AGENT THREAD (thread ids recorded:
//                   never the user's thread, never the loop's), the new pages are allocatable and the LOOP's own allocation takes one through its production sink,
//                   shutdown joins every agent; no growth after Stop.
//   lowwater_slow   the same with a slow extension (the T-proof method): user allocations keep running inside the window, longest < a quarter of it.
//   urgent_refused  F2: a user allocation at the reserve is refused at once, a system allocation still succeeds, the urgent lane replaces the normal one.
//   cooldown        F3/F4: manual clock: success cooldown defers, an emergency bypasses it, the policy maximum refuses, the refusal back-off defers, a command
//                   bypasses it only with the flag.
//   timer           F5: the 900 s timer starts PAMA then FCMA; above the low-water mark it is no_action.
//   lifecycle       F6b/d: deadline monitor sends the cooperative cancel, nothing is published, L5 restarts by policy, FCMA is the worker's parent.
//   notdraining     F6c: a worker that ignores the cancel is marked not draining after the grace (never forced).
//   restart_failed  F6b: a worker that throws is restarted by policy; the restart budget opens the circuit.
//   uncertain       decision 10: an uncertain commit quarantines the index; the next attempt does Reset+Build from the file.
//   refusals        host free-space guard, policy maximum, growth disabled, per-action cap: distinct codes, file unchanged.
//   coordinator     the PRODUCTION start: ServerAgentRuntime::StartCoordinator starts the frame; Stop joins it.
//   shutdown_inflight  Stop during a growth: cooperative cancel before page zero's write.
//   tail            decision 9: a ragged tail is reported in the SERVING open's report (message vector: code, declared/observed/unaccounted values) and the next growth
//                   discards exactly that tail.
// After every child: the file is read RAW by the independent oracle (the allocation chain verifies against page zero's total, the file is at least that long) and
// the production serving open in a NEW process accepts it. The proof ends with the single-file assertion.
//
// NOT HERE (RED with its cause: proof_r2_growth_agents_unbuilt): metric rows; the L4 growth worker's own principal; the engine API/SBLR growth command; the policy
// carrier; shadow growth; non-zero filespaces; the embedded open. OLD (until audit P3/P4, 2026-12-05) this line also named durable agent evidence rows, audit-chain entries
// and per-agent principals/rights: those are now written by the frame and proven from the file by proof_r2_growth_evidence and proof_r2_principals (the scenarios below
// still run the same agents; where a growth run now also writes its evidence, the assertions that counted a run's transactions are updated with OLD/NEW in the child).

#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"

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
namespace d = scratchbird::storage::disk;
namespace fs = std::filesystem;
using gr::u64;
using u32 = std::uint32_t;

struct ChildRun {
  int status = -1;
  std::string output;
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
      run.output += pending.substr(0, nl + 1);
      pending.erase(0, nl + 1);
    }
  }
  if (!pending.empty()) run.lines.push_back(pending);
  const int rc = ::pclose(pipe);
  run.status = WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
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
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} --serving-bin PATH --child-bin PATH\n");
    return 2;
  }
  const std::string serving_bin = st::ProofServingBinFromArguments(argc, argv);
  std::string child_bin;
  for (int i = 1; i + 1 < argc; ++i)
    if (std::string(argv[i]) == "--child-bin") child_bin = argv[i + 1];
  std::printf("PROOF r2_growth_agents page_size=%u%s\n", S, S == 4096 ? " (tentative size)" : "");
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r2_growth_agents");
  const u64 T0 = 2 * gr::MemberTotal(S) + gr::NativeResourceContentPages(S);  // OLD 2 * SmallTotal(S) (2026-12-15: twice the old room plus ONE pack extent)
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("A.1 FAIL create refused: %s %s\n", created.code.c_str(), created.detail.c_str());
    return rep.Finish("r2_growth_agents", S, fixture) | 1;
  }
  st::ProofFinding head;
  head.Require(!child_bin.empty() && fs::exists(child_bin), "A.1 --child-bin names the serving child");
  head.Require(!serving_bin.empty(), "A.1 --serving-bin names the serving binary (the reopen check)");
  rep.Report("A.1 inputs", head);
  if (!head.ok) return rep.Finish("r2_growth_agents", S, fixture) | 1;

  const std::vector<std::string> scenarios{"lowwater",   "lowwater_slow", "urgent_refused", "cooldown", "timer",       "lifecycle",
                                            "notdraining", "restart_failed", "uncertain",     "refusals", "coordinator", "shutdown_inflight", "tail"};
  for (const auto& scenario : scenarios) {
    st::ProofFinding f;
    const std::string copy_name = "scenario_" + scenario + ".sbdb";
    const auto copy = fixture.CopyDatabaseTo(copy_name);
    if (scenario == "tail") {  // craft an unaccounted tail on the copy (two whole pages and 17 bytes), as proof_r0_growth G.7 does
      gr::OpenFile raw(copy, true);
      f.Require(raw.ok, "tail: the copy opens to craft the tail");
      if (raw.ok) {
        const u64 declared = raw.zero.total_pages * S;
        f.Require(raw.sink->ExtendTo(declared + 2ull * S + 17, d::CarefulExtendReservation::require_native).ok(), "tail: the tail is reserved");
        std::vector<scratchbird::core::platform::byte> junk(2ull * S + 17, 0xEE);
        f.Require(raw.sink->WriteAt(declared, junk).ok() && raw.sink->Sync().ok(), "tail: the tail holds junk");
      }
    }
    const auto before_bytes = gr::FileLength(copy);
    const auto run = RunChild("'" + child_bin + "' " + scenario + " '" + copy.string() + "'");
    std::string result_line;
    for (const auto& line : run.lines) {
      if (line.rfind("CHECK_FAIL ", 0) == 0) f.Require(false, scenario + ": " + line.substr(11));
      if (line.rfind("CHILD_RESULT", 0) == 0) result_line = line;
      if (line.rfind("PROOF ", 0) == 0) f.Note(scenario + ": " + line.substr(6));
      if (line.rfind("REFUSED", 0) == 0) f.Require(false, scenario + ": the serving open was refused: " + line);
    }
    f.Require(!result_line.empty() && result_line.find("failures=0") != std::string::npos && run.status == 0,
              scenario + ": the child finished clean (status " + std::to_string(run.status) + "): " + result_line);
    f.Note(scenario + ": file bytes before=" + std::to_string(before_bytes) + " after=" + std::to_string(gr::FileLength(copy)));

    // the independent oracle on the file the agents left, read raw (the child exited: the file is ours again)
    {
      gr::OpenFile after(copy, false);
      f.Require(after.ok, scenario + ": the file opens offline after the child: " + after.error);
      if (after.ok) {
        const auto total = after.zero.total_pages;
        const auto oracle = gr::OracleReadChain(copy, S, after.binding.allocation_root.page_number, total);
        f.Require(oracle.ok(), scenario + ": the allocation chain verifies against page zero's total (" + std::to_string(total) + "): " + oracle.error);
        f.Require(gr::FileLength(copy) >= total * S, scenario + ": the file is at least as long as page zero declares");
        f.Note(scenario + ": page zero total=" + std::to_string(total) + " (created " + std::to_string(T0) + ") file=" + std::to_string(gr::FileLength(copy)) +
               " allocated=" + std::to_string(oracle.allocated_live) + " free=" + std::to_string(oracle.free_live));
      }
    }
    // the production serving open in a NEW process accepts it (an unaccounted tail, if any, is reported, never refused)
    {
      const auto reopened = RunChild("'" + serving_bin + "' serve '" + copy.string() + "'");
      const std::string first = reopened.lines.empty() ? std::string() : reopened.lines.front();
      f.Require(reopened.status == 0 && first.rfind("SERVING state=serving ", 0) == 0, scenario + ": the serving open accepts the file the agents left: " + first);
    }

    // scenario-specific evidence from the child's PROOF lines
    if (scenario == "lowwater" || scenario == "lowwater_slow") {
      const auto threads = FindLine(run, "threads");
      std::set<std::string> ids;
      for (const char* key : {"user", "loop", "l5", "fcma", "worker"}) ids.insert(Field(threads, key));
      f.Require(!threads.empty() && ids.size() == 5 && !ids.count(""), scenario + ": thread-id evidence: user, loop, L5, FCMA and the worker are five different threads: " + threads);
      const auto growth = FindLine(run, "growth");
      f.Require(Field(growth, "outcome") == "grown" && Field(growth, "committed") == "1", scenario + ": the agent's growth committed: " + growth);
      const u64 expected_pages = scratchbird::storage::page::GrowthIncrementPagesForBytes(S);
      f.Require(Field(growth, "pages") == std::to_string(expected_pages), scenario + ": the growth is " + std::to_string(expected_pages) + " pages (nearest 10 MiB)");
    }
    rep.Report("S." + scenario, f);
    std::error_code ec;
    fs::remove(copy, ec);
  }
  return rep.Finish("r2_growth_agents", S, fixture);
}
