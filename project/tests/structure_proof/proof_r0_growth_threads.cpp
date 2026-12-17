// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_THREADS (tests.md group G; native growth step S4; the PROOF OF THE THREADING PRINCIPLE, owner 2026-12-03).
//
// "Management work runs on its own thread and must not make user work wait." A growth runs on a MANAGEMENT thread (its ManagementPort bound to it, its
// own descriptor) while FOUR user allocator threads allocate through the shared allocation index and TWO reader threads read pages, all on the
// user device. The growth's extension is made SLOW by a test sink that sleeps in ExtendTo (the stand-in for a long posix_fallocate chunk); every user
// call is timestamped. Assertions (numbers are printed; this is a measurement of the lock discipline, not a performance claim, standing rule M4):
//   T.1 allocator calls complete WHILE the extension sleeps: at least a minimum number of allocations began and ended inside the sleep windows, and the
//       longest of them is far below one sleep (a quarter of it): no user allocation waited for the growth's extension;
//   T.2 the readers' longest page read inside the windows is likewise far below the sleep;
//   T.3 the growth completed (page zero, index == oracle) and every allocated page is distinct and inside the NEW total (allocations that ran after
//       the publication use the new range or the old free pages);
//   T.4 NEGATIVE CONTROL (the tool can fail): the same measurement with a growth that holds the allocation mutex across its extension (what a growth that
//       ran on the user's lock would do) makes the in-window allocation latency approach the sleep: the metric detects the violation it is there to catch.
// Ends by asserting only the database file exists.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <set>
#include <thread>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using gr::u64;
using u32 = std::uint32_t;
using Clock = std::chrono::steady_clock;
using Ns = std::int64_t;
Ns Now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }

u32 S = 0;

gr::OracleChain OracleOf(const fs::path& p) {
  gr::OracleChain bad;
  const auto z = gr::RawPageZero(p, S);
  if (!z) {
    bad.error = "page zero unreadable";
    return bad;
  }
  u64 root = 0;
  for (const auto& r : z->roots)
    if (r.kind == 3) root = r.page_number;
  return gr::OracleReadChain(p, S, root, z->total_pages);
}

// Sleeps in ExtendTo (outside any lock, or INSIDE the allocation mutex for the negative control) and records each sleep window.
class SlowExtendSink final : public d::CarefulWriteSink {
 public:
  SlowExtendSink(d::CarefulWriteSink& inner, std::chrono::milliseconds sleep, pg::AllocationMapIndex* hold) : inner_(inner), sleep_(sleep), hold_(hold) {}
  d::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override { return inner_.WriteAt(o, b); }
  d::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override { return inner_.ReadAt(o, b); }
  d::BoundedIoResult Sync() override { return inner_.Sync(); }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
  d::CarefulExtendResult ExtendTo(u64 n, d::CarefulExtendReservation r) noexcept override {
    std::unique_lock<std::mutex> held;
    if (hold_) held = hold_->LockAllocation();  // the negative control only
    const Ns a = Now();
    std::this_thread::sleep_for(sleep_);
    const Ns b = Now();
    windows.push_back({a, b});
    held = {};
    return inner_.ExtendTo(n, r);
  }
  d::CarefulSizeResult ObserveSize() noexcept override { return inner_.ObserveSize(); }
  d::CarefulTruncateResult TruncateTo(u64 n) noexcept override { return inner_.TruncateTo(n); }
  std::vector<std::pair<Ns, Ns>> windows;  // written by the management thread only, read after it joined

 private:
  d::CarefulWriteSink& inner_;
  std::chrono::milliseconds sleep_;
  pg::AllocationMapIndex* hold_;
};

struct Call {
  Ns begin, end;
  bool ok;
  u64 page;
};
struct Measure {
  bool growth_ok = false;
  std::string growth_error;
  std::vector<std::pair<Ns, Ns>> windows;
  std::vector<Call> allocs, reads;
  std::set<u64> pages;
  u64 new_total = 0, old_total = 0;
  double growth_ms = 0;
};

// One run: copy the base, user device on this thread, management thread with the slow sink, allocators and readers.
Measure Run(const fs::path& path, u64 growth_pages, std::chrono::milliseconds sleep, bool hold_the_allocation_mutex) {
  Measure m;
  gr::OpenFile user(path, true);
  if (!user.ok) {
    m.growth_error = "open";
    return m;
  }
  pg::AllocationMapIndex index;
  auto binding = user.binding;
  binding.index = &index;
  if (index.Build(*user.sink, user.binding) != pg::AllocationWriteError::none) {
    m.growth_error = "build";
    return m;
  }
  m.old_total = index.total_pages();
  const u64 free_at_start = index.free_count();
  const u64 per_thread_cap = std::max<u64>(5, free_at_start / 10);
  std::atomic<bool> go{false}, stop{false};
  std::atomic<int> started{0};
  std::mutex out_mutex;
  gr::GrowthIds ids;
  // management thread: owns the port; the slow sink wraps it
  std::thread manager([&] {
    d::ManagementPort port;
    if (!port.Open(user.device, S, m.old_total).ok()) {
      m.growth_error = "port";
      return;
    }
    SlowExtendSink slow(port, sleep, hold_the_allocation_mutex ? &index : nullptr);
    pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(user, &slow, &port, &index, &ids));
    pg::GrowthOperationRequest rq;
    rq.request_uuid = ids.Next();
    rq.filespace_uuid = user.zero.bootstrap.filespace_uuid;
    rq.value = growth_pages;
    pg::GrowthPolicy policy;
    policy.io_chunk_bytes = ((growth_pages + 1) / 2) * S;  // two reservation chunks: two sleep windows
    while (started.load() < 6) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    go.store(true);
    const Ns t0 = Now();
    const auto r = grower.Grow(rq, policy);
    m.growth_ms = static_cast<double>(Now() - t0) / 1e6;
    m.growth_ok = r.ok();
    m.growth_error = pg::GrowthErrorCode(r.error);
    m.new_total = r.new_total_pages;
    m.windows = slow.windows;
    stop.store(true);
    (void)port.Close();
  });
  std::vector<std::thread> users;
  for (int t = 0; t < 4; ++t) {
    users.emplace_back([&, t] {
      d::FileDeviceCarefulWriteSink sink(user.device);
      gr::IdSource src;
      std::vector<Call> mine;
      std::set<u64> pages;
      ++started;
      while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      for (u64 i = 0; i < per_thread_cap && !stop.load(); ++i) {
        pg::PageAllocationRequest rq;
        rq.page_type = gr::PickRegisteredPageType();
        rq.owner_uuid = src.Next();
        rq.page_uuid = src.Next();
        rq.allocation_uuid = src.Next();
        const Ns a = Now();
        const auto r = pg::AllocatePage(sink, binding, rq);
        const Ns b = Now();
        mine.push_back({a, b, r.ok(), r.ok() ? r.page_number : 0});
        if (r.ok()) pages.insert(r.page_number);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
      (void)t;
      std::lock_guard lock(out_mutex);
      m.allocs.insert(m.allocs.end(), mine.begin(), mine.end());
      m.pages.insert(pages.begin(), pages.end());
    });
  }
  for (int t = 0; t < 2; ++t) {
    users.emplace_back([&, t] {
      d::FileDeviceCarefulWriteSink sink(user.device);
      std::vector<Call> mine;
      std::vector<scratchbird::core::platform::byte> buf(S);
      ++started;
      while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      u64 page = 0;
      while (!stop.load()) {
        const Ns a = Now();
        const auto r = sink.ReadAt((page % m.old_total) * S, buf);
        const Ns b = Now();
        mine.push_back({a, b, r.ok(), page % m.old_total});
        page += 7 + t;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      std::lock_guard lock(out_mutex);
      m.reads.insert(m.reads.end(), mine.begin(), mine.end());
    });
  }
  manager.join();
  for (auto& u : users) u.join();
  user.Close();
  return m;
}

struct Stats {
  u64 inside = 0;
  double max_inside_ms = 0, max_all_ms = 0;
  double median_inside_ms = 0, p90_inside_ms = 0;  // audit P3 (owner exception 2026-12-05): the RELATIVE criterion's inputs
  u64 failed = 0;
};
// SEARCH_KEY: SB_LATENCY_RATIO_RELATIVE_CRITERION (owner exception 2026-12-05, load-sensitive latency-ratio assertions only).
// OLD: "no call inside a window took a quarter of the window" (a MAXIMUM: one scheduler hiccup under -j load tripped it although no allocation waited for the growth).
// NEW: the MEDIAN and the P90 of the calls inside the windows are below fractions of the window (1/4 and 1/2): a call that waits for the growth waits about a WINDOW,
// so a growth on the user's lock makes the whole distribution approach the window, while a hiccup moves neither statistic. The OLD absolute bound is kept as a fail-high
// CEILING (no call inside a window took a whole window: only a real stall trips it). The negative control (T.4) must FAIL this criterion with the same statistics, AND the
// in-window statistics must be far below the control's MEASURED IN THE SAME RUN (median < control median / 4, p90 < control median / 2): a ratio, so machine load, which
// moves the device latency of every call (a first draft with fractions of 1/20 and 1/8 failed at 80 ms medians under -j3 load, where each allocation's sync took 80 ms),
// moves both sides. (Measured under load: in-window median 79-91 ms, p90 95-190 ms; control median 1083-1104 ms of a 1000 ms window.)
inline double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[static_cast<std::size_t>(p * static_cast<double>(v.size() - 1))];
}
inline bool RelativeLatencyCriterion(double median_ms, double p90_ms, double max_ms, double window_ms) {
  return window_ms > 0 && median_ms < window_ms / 4 && p90_ms < window_ms / 2 && max_ms < window_ms;
}
inline bool FarBelowControl(double median_ms, double p90_ms, double control_median_ms) { return median_ms < control_median_ms / 4 && p90_ms < control_median_ms / 2; }
Stats Summarize(const std::vector<Call>& calls, const std::vector<std::pair<Ns, Ns>>& windows) {
  Stats s;
  std::vector<double> inside_ms;
  for (const auto& c : calls) {
    const double ms = static_cast<double>(c.end - c.begin) / 1e6;
    s.max_all_ms = std::max(s.max_all_ms, ms);
    if (!c.ok) ++s.failed;
    bool inside = false;
    for (const auto& w : windows) inside = inside || (c.begin >= w.first && c.end <= w.second);
    if (inside) {
      ++s.inside;
      s.max_inside_ms = std::max(s.max_inside_ms, ms);
      inside_ms.push_back(ms);
    }
  }
  s.median_inside_ms = Percentile(inside_ms, 0.5);
  s.p90_inside_ms = Percentile(inside_ms, 0.9);
  return s;
}
}  // namespace

int main(int argc, char** argv) {
  double t1_median_ms = 0, t1_p90_ms = 0;  // T.1's in-window statistics, compared with the control's (T.4)
  S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_threads page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_threads");
  const u64 T0 = gr::TwoMapTotal(S) * 2 - gr::NativeResourceContentPages(S);  // enough free pages for the allocators. OLD TwoMapTotal(S) * 2 (2026-12-15: the doubled room plus ONE pack extent)
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("T.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const auto base = fixture.database_path();
  const auto o0 = OracleOf(base);
  const u64 C = gr::OracleSlotsPerPage(S);
  // across a boundary (a link write under the mutex too), bounded in size
  const u64 growth = std::min<u64>((o0.covered - T0) + C + 1, (200ull << 20) / S);
  const std::chrono::milliseconds sleep(1000);
  const auto make_copy = [&](const char* name) {
    const auto p = fixture.directory() / name;
    fs::copy_file(base, p, fs::copy_options::overwrite_existing);
    return p;
  };
  {  // T.1-T.3
    st::ProofFinding f;
    const auto p = make_copy("threads_run.bin");
    const auto m = Run(p, growth, sleep, false);
    f.Require(m.growth_ok, "T.1 the growth completes on the management thread: " + m.growth_error);
    f.Require(m.windows.size() == 2, "T.1 two slow extension windows were recorded (" + std::to_string(m.windows.size()) + ")");
    const auto a = Summarize(m.allocs, m.windows);
    const auto r = Summarize(m.reads, m.windows);
    const double window_ms = m.windows.empty() ? 0 : static_cast<double>(m.windows[0].second - m.windows[0].first) / 1e6;
    f.Note("allocations: " + std::to_string(m.allocs.size()) + " total, " + std::to_string(a.inside) + " began and ended inside the extension windows (" + std::to_string(window_ms) +
           " ms each); longest inside a window " + std::to_string(a.max_inside_ms) + " ms; longest overall " + std::to_string(a.max_all_ms) + " ms (growth took " + std::to_string(m.growth_ms) + " ms)");
    f.Note("reads: " + std::to_string(m.reads.size()) + " total, " + std::to_string(r.inside) + " inside the windows; longest inside " + std::to_string(r.max_inside_ms) + " ms; longest overall " + std::to_string(r.max_all_ms) + " ms");
    f.Require(a.inside >= 8, "T.1 at least 8 user allocations COMPLETED inside the extension windows (" + std::to_string(a.inside) + ")");
    // OLD: f.Require(a.max_inside_ms < window_ms / 4, "T.1 no allocation inside a window took a quarter of the window ...")
    // NEW (owner exception, SB_LATENCY_RATIO_RELATIVE_CRITERION): median < window/4, p90 < window/2, absolute ceiling max < window; and far below the control (T.4).
    t1_median_ms = a.median_inside_ms;
    t1_p90_ms = a.p90_inside_ms;
    f.Note("allocations inside the windows: median " + std::to_string(a.median_inside_ms) + " ms, p90 " + std::to_string(a.p90_inside_ms) + " ms");
    f.Require(RelativeLatencyCriterion(a.median_inside_ms, a.p90_inside_ms, a.max_inside_ms, window_ms),
              "T.1 the allocations inside the windows do not wait for the growth: median " + std::to_string(a.median_inside_ms) + " < window/4, p90 " + std::to_string(a.p90_inside_ms) +
                  " < window/2, longest " + std::to_string(a.max_inside_ms) + " < the window (" + std::to_string(window_ms) + " ms)");
    f.Require(a.failed == 0, "T.1 every user allocation succeeded (none was refused or failed: " + std::to_string(a.failed) + ")");
    // OLD: r.inside >= 20 && r.max_inside_ms < window_ms / 4.  NEW: the same relative criterion on the reads.
    f.Require(r.inside >= 20 && RelativeLatencyCriterion(r.median_inside_ms, r.p90_inside_ms, r.max_inside_ms, window_ms),
              "T.2 readers read freely inside the windows (" + std::to_string(r.inside) + " reads, median " + std::to_string(r.median_inside_ms) + " ms, p90 " + std::to_string(r.p90_inside_ms) +
                  " ms, longest " + std::to_string(r.max_inside_ms) + " ms)");
    const auto o = OracleOf(p);
    f.Require(o.ok() && o.total == m.new_total, "T.3 page zero declares the new total and the oracle accepts the chain: " + o.error);
    f.Require(m.pages.size() == m.allocs.size() - a.failed && (m.pages.empty() || *m.pages.rbegin() < m.new_total), "T.3 every allocated page is distinct and inside the new total (" + std::to_string(m.pages.size()) + " pages)");
    rep.Report("T.1-T.3 allocators and readers run while the growth's extension sleeps", f);
    fs::remove(p);
  }
  {  // T.4 negative control
    st::ProofFinding f;
    const auto p = make_copy("threads_control.bin");
    const auto m = Run(p, growth, sleep, true);
    f.Require(m.growth_ok, "T.4 the control growth completes: " + m.growth_error);
    const auto a = Summarize(m.allocs, m.windows);
    // In the control the sleep happens WITH the allocation mutex held: an allocation cannot start inside a window (it blocks until the end), so the
    // measure is the longest allocation that OVERLAPS a window.
    double max_overlap_ms = 0;
    for (const auto& c : m.allocs)
      for (const auto& w : m.windows)
        if (c.end > w.first && c.begin < w.second) max_overlap_ms = std::max(max_overlap_ms, static_cast<double>(c.end - c.begin) / 1e6);
    const double window_ms = m.windows.empty() ? 0 : static_cast<double>(m.windows[0].second - m.windows[0].first) / 1e6;
    f.Note("control: longest allocation overlapping a window " + std::to_string(max_overlap_ms) + " ms of a " + std::to_string(window_ms) + " ms window");
    f.Require(max_overlap_ms > window_ms / 2, "T.4 a growth that holds the allocation mutex across its extension makes user allocations wait about a window (the proof's metric detects it)");
    // The control must FAIL the NEW relative criterion too (that is the proof the criterion can fail): the allocations overlapping a window in the control, as statistics.
    std::vector<double> overlapping_ms;
    for (const auto& c : m.allocs)
      for (const auto& w : m.windows)
        if (c.end > w.first && c.begin < w.second) {
          overlapping_ms.push_back(static_cast<double>(c.end - c.begin) / 1e6);
          break;
        }
    const double cm = Percentile(overlapping_ms, 0.5), cp = Percentile(overlapping_ms, 0.9);
    f.Note("control: allocations overlapping a window: " + std::to_string(overlapping_ms.size()) + ", median " + std::to_string(cm) + " ms, p90 " + std::to_string(cp) + " ms");
    f.Require(!overlapping_ms.empty() && !RelativeLatencyCriterion(cm, cp, max_overlap_ms, window_ms),
              "T.4 the control FAILS the relative criterion (median " + std::to_string(cm) + " ms vs window/4 = " + std::to_string(window_ms / 4) + " ms): the criterion can fail");
    f.Require(FarBelowControl(t1_median_ms, t1_p90_ms, cm),
              "T.4 the in-window allocations of T.1 are far below the control measured in this run: median " + std::to_string(t1_median_ms) + " ms < control median/4 = " + std::to_string(cm / 4) +
                  " ms, p90 " + std::to_string(t1_p90_ms) + " ms < control median/2 = " + std::to_string(cm / 2) + " ms");
    rep.Report("T.4 negative control: a growth on the user's lock IS detected", f);
    fs::remove(p);
  }
  return rep.Finish("r0_growth_threads", S, fixture);
}
