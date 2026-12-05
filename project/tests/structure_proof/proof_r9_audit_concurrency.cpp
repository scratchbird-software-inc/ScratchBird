// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_AUDIT_CONCURRENCY (durable writers P2, tests.md A7 as revised by design-writer-threading.md; owner THREADING CORRECTION).
//
// The audit chain under concurrent writers at one page size S, on a production-created file:
//   AGENT threads (4), each with its OWN ManagementPort (own descriptor, thread-affine, write scope = the chain's tail/spare pages and the allocation
//   maps), append audited runs (request entry then completed entry under one run/transaction UUID) and prepare the spare page off the path;
//   USER-path threads (2) append through the owner device sink, in their own threads, under the same chain mutex;
//   a READER thread verifies the whole chain (VerifyAuditChain through its own management port: reads only, no lock) continuously.
// Asserted: every append succeeds (no drop, there is no queue and no busy refusal), the final entry count is exact, ordinals are unique and gap-free
// and every hash link holds (the NEW-PROCESS independent oracle), per-run order is preserved (request before completed), every reader pass found a
// chain it could verify clean, no management port refused a chain write, and USER APPEND LATENCY: user appends are timed in a phase WITH the agent
// threads at work (heavy spare preparation and page allocation) and in a quiet phase; no user append waits longer than the bound, and the p50/p99 of
// both phases are printed. The bound (2 s per append) is the thread-correction's meaning of "must not make user work wait": an append that waited behind
// management work for seconds would fail it; it is not a performance claim.
#include "native_audit_rig.hpp"
#include "growth_proof_main.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

namespace {
namespace st = scratchbird::tests;
namespace au = scratchbird::tests::audit;
namespace gr = scratchbird::tests::growth;
namespace pg = scratchbird::storage::page;
namespace d = scratchbird::storage::disk;
using Clock = std::chrono::steady_clock;
}  // namespace

int main(int argc, char** argv) {
  if (const int child = au::OracleChildMain(argc, argv); child >= 0) return child;
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r9_audit_concurrency page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r9_audit_concurrency");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r9_audit_concurrency page_size=%u failures=1\nFIRST_FAILING_LINE create %s\n", S, created.code.c_str());
    return 1;
  }
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (std::filesystem::current_path() / argv[0]).string();
  constexpr unsigned kAgents = 4, kRunsPerAgent = 40, kUsers = 2, kUserAppends = 60;
  std::uint64_t expected = 1;  // the genesis entry
  {
    st::ProofFinding f;
    au::AuditRig rig(fixture.database_path());
    f.Require(rig.ok, "the rig opens and loads: " + rig.error);
    if (rig.ok) {
      pg::AuditManagementWriteScope scope(*rig.chain, rig.index);
      std::atomic<bool> go{false}, stop_reader{false};
      std::atomic<std::uint64_t> failures{0}, refused_range{0}, reader_passes{0}, reader_errors{0};
      std::mutex lat_mutex;
      std::vector<double> quiet_us, busy_us;
      // ---- phase 1: users only (quiet)
      const auto user_body = [&](unsigned id, std::vector<double>& out, unsigned base_tag) {
        std::vector<double> mine;
        for (unsigned i = 0; i < kUserAppends; ++i) {
          const auto txn = au::TestUuid(base_tag + id * 1000 + i);
          const auto t0 = Clock::now();
          const auto r = rig.chain->Append(*rig.file.sink, rig.Request(17, txn, 9000 + i, base_tag + i));
          mine.push_back(std::chrono::duration<double, std::micro>(Clock::now() - t0).count());
          if (!r.ok()) ++failures;
        }
        std::lock_guard lock(lat_mutex);
        out.insert(out.end(), mine.begin(), mine.end());
      };
      {
        std::vector<std::thread> users;
        for (unsigned u = 0; u < kUsers; ++u) users.emplace_back(user_body, u, std::ref(quiet_us), 100u);
        for (auto& t : users) t.join();
        expected += kUsers * kUserAppends;
      }
      // ---- phase 2: agents + users + a reader
      std::thread reader([&] {
        d::ManagementPort port;
        if (!port.Open(rig.file.device, rig.file.page_size(), rig.file.zero.total_pages).ok()) {
          ++reader_errors;
          return;
        }
        auto binding = rig.binding;
        binding.allocation_index = nullptr;
        binding.issuer = nullptr;
        binding.read_only_database = true;
        while (!stop_reader.load()) {
          const auto report = pg::VerifyAuditChain(port, binding, {});
          ++reader_passes;
          if (!report.clean()) ++reader_errors;
        }
        (void)port.Close();
      });
      std::vector<std::thread> agents;
      for (unsigned a = 0; a < kAgents; ++a)
        agents.emplace_back([&, a] {
          d::ManagementPort port;
          if (!port.Open(rig.file.device, rig.file.page_size(), rig.file.zero.total_pages).ok()) {
            ++failures;
            return;
          }
          port.AddWriteScope(&scope);
          while (!go.load()) std::this_thread::yield();
          for (unsigned run = 0; run < kRunsPerAgent; ++run) {
            const auto txn = au::TestUuid(50000 + a * 1000 + run);
            for (const unsigned kind : {17u, 18u}) {
              auto request = rig.Request(kind, txn, 7000 + run, a);
              request.management = true;  // an agent: it yields the chain mutex to a waiting user append
              const auto r = rig.chain->Append(port, request);
              if (!r.ok()) ++failures;
              if (rig.chain->SpareNeeded()) (void)rig.chain->PrepareSpare(port);  // the heavy part, off the serialized section
            }
          }
          refused_range += port.refused_range();
          (void)port.Close();
        });
      std::vector<std::thread> users;
      for (unsigned u = 0; u < kUsers; ++u) users.emplace_back(user_body, u, std::ref(busy_us), 300u);
      go.store(true);
      for (auto& t : agents) t.join();
      for (auto& t : users) t.join();
      stop_reader.store(true);
      reader.join();
      expected += static_cast<std::uint64_t>(kAgents) * kRunsPerAgent * 2 + kUsers * kUserAppends;
      f.Require(failures.load() == 0, "every append succeeded (no drop, no refusal): " + std::to_string(failures.load()) + " failures");
      f.Require(refused_range.load() == 0, "no management port refused a chain write: " + std::to_string(refused_range.load()));
      f.Require(reader_passes.load() > 0 && reader_errors.load() == 0, "the concurrent reader verified clean on every pass (" + std::to_string(reader_passes.load()) + " passes, " + std::to_string(reader_errors.load()) + " not clean)");
      f.Require(rig.chain->head().entries == expected, "the engine head counts every entry: " + std::to_string(rig.chain->head().entries) + " vs " + std::to_string(expected));
      const auto pct = [](std::vector<double> v, double p) { std::sort(v.begin(), v.end()); return v.empty() ? 0.0 : v[static_cast<std::size_t>(p * (v.size() - 1))]; };
      const double qmax = quiet_us.empty() ? 0 : *std::max_element(quiet_us.begin(), quiet_us.end());
      const double bmax = busy_us.empty() ? 0 : *std::max_element(busy_us.begin(), busy_us.end());
      char line[256];
      std::snprintf(line, sizeof line, "user append latency (us): quiet p50=%.0f p99=%.0f max=%.0f | with agents p50=%.0f p99=%.0f max=%.0f", pct(quiet_us, .5), pct(quiet_us, .99), qmax, pct(busy_us, .5), pct(busy_us, .99), bmax);
      f.Note(line);
      const auto stats = rig.chain->stats();
      std::snprintf(line, sizeof line, "chain mutex: %llu appends, longest wait for the mutex %llu us, longest hold %llu us, longest durable plan (write+sync) %llu us",
                    static_cast<unsigned long long>(stats.appends), static_cast<unsigned long long>(stats.max_lock_wait_us),
                    static_cast<unsigned long long>(stats.max_hold_us), static_cast<unsigned long long>(stats.max_plan_us));
      f.Note(line);
      f.Require(bmax < 2'000'000.0, "no user append waited 2 s or more behind management work (max " + std::to_string(bmax) + " us)");
    }
    rig.Close();
    rep.Report("A7.1 agents (own management ports) + users + a reader appending/verifying concurrently", f);
  }
  {
    st::ProofFinding f;
    const auto run = au::RunOracleInNewProcess(self, fixture.database_path(), S);
    f.Require(run.ran && run.error.empty(), "the new-process oracle accepts the chain (links, ordinals, page roots): " + run.error);
    f.Require(run.entries == expected, "the oracle counts exactly the expected entries: " + std::to_string(run.entries) + " vs " + std::to_string(expected));
    // per-run order: for every transaction with both kinds, the request (17) precedes the completion (18)
    std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> order;  // txn -> (ordinal of 17, ordinal of 18)
    for (const auto& e : run.entry_list) {
      auto& slot = order[e.txn];
      if (e.kind == 17 && slot.first == 0) slot.first = e.ordinal + 1;
      if (e.kind == 18 && slot.second == 0) slot.second = e.ordinal + 1;
    }
    std::uint64_t pairs = 0, misordered = 0;
    for (const auto& [txn, p] : order)
      if (p.first && p.second) {
        ++pairs;
        if (p.first > p.second) ++misordered;
      }
    f.Require(pairs == kAgents * kRunsPerAgent && misordered == 0, "per-run order preserved: " + std::to_string(pairs) + " runs, " + std::to_string(misordered) + " out of order");
    rep.Report("A7.2 new-process oracle: no entry lost, no torn chain, per-run order preserved", f);
  }
  return rep.Finish("r9_audit_concurrency", S, fixture);
}
