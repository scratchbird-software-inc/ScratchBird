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
  // the negative control (audit P3 follow-up): management writers whose durable plan is SLOW (they hold the chain mutex for the delay), fewer of them and of the users' appends
  constexpr unsigned kControlAgents = 4, kControlRuns = 3, kControlUserAppends = 30;
  constexpr unsigned kControlDelayMs = 100;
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
      const auto user_body = [&](unsigned id, std::vector<double>& out, unsigned base_tag, unsigned count) {
        std::vector<double> mine;
        for (unsigned i = 0; i < count; ++i) {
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
        for (unsigned u = 0; u < kUsers; ++u) users.emplace_back(user_body, u, std::ref(quiet_us), 100u, kUserAppends);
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
      for (unsigned u = 0; u < kUsers; ++u) users.emplace_back(user_body, u, std::ref(busy_us), 300u, kUserAppends);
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
      // SB_LATENCY_RATIO_RELATIVE_CRITERION (owner exception 2026-12-05, applies to this latency-ratio assertion only). OLD: only the absolute 2 s bound above (a user append
      // behind management work for seconds). NEW: the absolute bound stays as the fail-high CEILING, and the MEDIAN and P90 of the user append latency WITH agents at work are
      // compared with the same run's QUIET phase (a ratio, so machine load moves both): median < 2.5 x quiet median, p90 < 3.5 x quiet p90. A negative control (below) -
      // the same writers appending as USER-class callers (no yielding) with SLOW durable plans (100 ms per write inside the serialized section) - must FAIL this criterion: the criterion can fail.
      const auto ratio_of = [](double busy, double quiet) { return quiet > 0 ? busy / quiet : 1e9; };
      const auto relative_ok = [&](const std::vector<double>& busy, double busy_max) {
        return ratio_of(pct(busy, .5), pct(quiet_us, .5)) < 2.5 && ratio_of(pct(busy, .9), pct(quiet_us, .9)) < 3.5 && busy_max < 2'000'000.0;
      };
      std::snprintf(line, sizeof line, "relative: with agents median x%.2f p90 x%.2f of the quiet phase (criterion: < x2.5 and < x3.5)", ratio_of(pct(busy_us, .5), pct(quiet_us, .5)), ratio_of(pct(busy_us, .9), pct(quiet_us, .9)));
      f.Note(line);
      f.Require(relative_ok(busy_us, bmax), "A7 user append latency with management agents at work stays within 2.5x (median) and 3.5x (p90) of the quiet phase, and under the 2 s ceiling");
      {
        // The CONTROL: management work that violates the design on BOTH counts: it does not yield to waiting users (appended as USER-class callers, so it queues in FIFO with
        // them) AND its durable plan is SLOW (a delay inside every write, so the chain mutex is held for it). Users then queue behind it, which is exactly what the
        // criterion must be able to detect. (With the real rule, management yields to waiting users, so even slow management work cannot queue them.)
        class SlowSink final : public d::CarefulWriteSink {
         public:
          SlowSink(d::CarefulWriteSink& inner, unsigned ms) : inner_(inner), ms_(ms) {}
          d::BoundedIoResult WriteAt(std::uint64_t o, std::span<const scratchbird::core::platform::byte> b) override {
            std::this_thread::sleep_for(std::chrono::milliseconds(ms_));
            return inner_.WriteAt(o, b);
          }
          d::BoundedIoResult ReadAt(std::uint64_t o, std::span<scratchbird::core::platform::byte> b) override { return inner_.ReadAt(o, b); }
          d::BoundedIoResult Sync() override { return inner_.Sync(); }
          bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
          d::CarefulExtendResult ExtendTo(std::uint64_t n, d::CarefulExtendReservation r) noexcept override { return inner_.ExtendTo(n, r); }
          d::CarefulSizeResult ObserveSize() noexcept override { return inner_.ObserveSize(); }
          d::CarefulTruncateResult TruncateTo(std::uint64_t n) noexcept override { return inner_.TruncateTo(n); }

         private:
          d::CarefulWriteSink& inner_;
          unsigned ms_;
        };
        std::vector<double> control_us;
        std::atomic<bool> go2{false};
        std::vector<std::thread> control_agents;
        for (unsigned a = 0; a < kControlAgents; ++a)
          control_agents.emplace_back([&, a] {
            d::ManagementPort port;
            if (!port.Open(rig.file.device, rig.file.page_size(), rig.file.zero.total_pages).ok()) {
              ++failures;
              return;
            }
            port.AddWriteScope(&scope);
            SlowSink slow(port, kControlDelayMs);
            while (!go2.load()) std::this_thread::yield();
            for (unsigned run = 0; run < kControlRuns; ++run) {
              const auto txn = au::TestUuid(80000 + a * 1000 + run);
              for (const unsigned kind : {17u, 18u}) {
                auto request = rig.Request(kind, txn, 8000 + run, a);
                request.management = false;  // the control: no yielding to waiting users (and the plan is slow): management work on the user's lock
                if (!rig.chain->Append(slow, request).ok()) ++failures;
                if (rig.chain->SpareNeeded()) (void)rig.chain->PrepareSpare(port);
              }
            }
            (void)port.Close();
          });
        std::vector<std::thread> control_users;
        for (unsigned u = 0; u < kUsers; ++u) control_users.emplace_back(user_body, u, std::ref(control_us), 600u, kControlUserAppends);
        go2.store(true);
        for (auto& t : control_agents) t.join();
        for (auto& t : control_users) t.join();
        expected += static_cast<std::uint64_t>(kControlAgents) * kControlRuns * 2 + kUsers * kControlUserAppends;
        const double cmax = control_us.empty() ? 0 : *std::max_element(control_us.begin(), control_us.end());
        std::snprintf(line, sizeof line, "control (user-class callers with plans slowed by %u ms): median x%.2f p90 x%.2f of the quiet phase", kControlDelayMs, ratio_of(pct(control_us, .5), pct(quiet_us, .5)), ratio_of(pct(control_us, .9), pct(quiet_us, .9)));
        f.Note(line);
        f.Require(failures.load() == 0 && !control_us.empty() && !relative_ok(control_us, cmax), "A7 the control FAILS the relative criterion: the criterion can fail (slow work that does not yield, held under the chain mutex, makes users wait)");
        f.Require(rig.chain->head().entries == expected, "the engine head counts every entry including the control's: " + std::to_string(rig.chain->head().entries) + " vs " + std::to_string(expected));
      }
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
    f.Require(pairs == kAgents * kRunsPerAgent + kControlAgents * kControlRuns && misordered == 0, "per-run order preserved: " + std::to_string(pairs) + " runs, " + std::to_string(misordered) + " out of order");
    rep.Report("A7.2 new-process oracle: no entry lost, no torn chain, per-run order preserved", f);
  }
  return rep.Finish("r9_audit_concurrency", S, fixture);
}
