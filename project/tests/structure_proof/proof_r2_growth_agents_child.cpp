// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_PROOF_R2_GROWTH_AGENTS_CHILD (native growth S9/S10; tests.md groups F, G; plan 2027-01-25-growth-agents/plan.md section 5).
//
// The SERVING child of proof_r2_growth_agents: ONE process = ONE production open (StartHostedEngine; the process gate binds a process after one open), then one
// scenario against the REAL agent frame (L5 + FCMA + PAMA + the growth worker, all threads), driven through the production allocation index, the production loop's
// session/transaction requests and the real management port. This binary compiles native_agent_frame.cpp itself with SB_NATIVE_AGENT_TEST_SEAMS (the sink wrapper and
// the phase hook; sb_server_core has none of those symbols), exactly as the serving test compiles the loop with its seams.
//
//   <scenario> <database path>     prints PROOF lines (key=value) and ends with CHILD_RESULT failures=N
//
// Scenarios: lowwater, lowwater_slow, urgent_refused, cooldown, timer, lifecycle, notdraining, restart_failed, uncertain, refusals, coordinator, shutdown_inflight, tail.
// EVIDENCE scenarios (audit P3/P4, driver proof_r2_growth_evidence; the durable assertions are the DRIVER's, through the independent raw oracle in a NEW process):
//   ev_ok, ev_refused, ev_fail_request, ev_fail_seal, ev_after_effect, ev_noaction, ev_crash, ev_full, ev_cancel, ev_user_race, ev_principals, ev_rights.

#include "allocation_map_index.hpp"
#include "allocation_map_writer.hpp"
#include "careful_write.hpp"
#include "disk_device.hpp"
#include "filespace_page_zero.hpp"
#include "growth_mailbox.hpp"
#include "management_port.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "native_growth_test_support.hpp"
#include "server/config.hpp"
#include "server/engine_host.hpp"
#include "server/native_agent_frame.hpp"
#include "server/native_database_loop.hpp"
#include "server/process_crypto_owner.hpp"
#include "server/server_agent_runtime.hpp"
#include "uuid.hpp"

#include <algorithm>
#include <atomic>
#include <csignal>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace srv = scratchbird::server;
namespace dk = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace gr = scratchbird::tests::growth;
namespace fs = std::filesystem;
using scratchbird::core::platform::Uuid;
using u64 = std::uint64_t;
using Clock = std::chrono::steady_clock;

int failures = 0;
std::uint32_t g_page_size = 0;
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
std::string Hash(std::thread::id id) { return std::to_string(std::hash<std::thread::id>{}(id)); }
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

std::string ThreadNames() {
  std::set<std::string> names;
  for (const auto& task : fs::directory_iterator("/proc/self/task")) {
    std::ifstream in(task.path() / "comm");
    std::string name;
    std::getline(in, name);
    names.insert(name);
  }
  std::string out;
  for (const auto& name : names) out += (out.empty() ? "" : ",") + name;
  return out;
}
bool AgentThreadsGone() {
  const auto names = ThreadNames();
  for (const char* n : {"sb-l5", "sb-fcma", "sb-pama", "sb-l4-growth"})
    if (names.find(n) != std::string::npos) return false;
  return true;
}

// ---- the production open ----------------------------------------------------------------------------------------------------------------
struct Served {
  srv::ServerBootstrapConfig config;
  srv::ServerProcessCryptoOwner crypto;
  srv::HostedEngineResult started;
  std::shared_ptr<srv::NativeDatabaseLoop> loop;
  std::string path;
};
bool Serve(Served& s, const std::string& path) {
  s.path = path;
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
  if (s.loop) {
    const auto kit = s.loop->BuildGrowthKit();
    if (kit) g_page_size = kit->page_size_bytes;
  }
  return s.loop != nullptr && g_page_size != 0;
}

// ---- a "user" writer: its own writable descriptor and the production allocation index, on the CALLING thread ----------------------------
struct UserWriter {
  dk::FileDevice device;
  std::unique_ptr<dk::FileDeviceCarefulWriteSink> sink;
  std::shared_ptr<const srv::NativeLoopGrowthKit> kit;
  gr::IdSource ids;
  unsigned page_type = 0;
  bool Open(const std::shared_ptr<const srv::NativeLoopGrowthKit>& k, const std::string& path) {
    kit = k;
    if (!device.OpenManagementDuplicateFromLease(kit->lease, path).ok()) return false;
    sink = std::make_unique<dk::FileDeviceCarefulWriteSink>(device);
    page_type = gr::PickRegisteredPageType();
    return true;
  }
  pg::PageAllocationResult Alloc(bool system = false) {
    pg::PageAllocationRequest rq;
    rq.page_type = page_type;
    rq.owner_uuid = ids.Next();
    rq.page_uuid = ids.Next();
    rq.allocation_uuid = ids.Next();
    rq.system_owned = system;
    return kit->index->AllocateOnePage(*sink, kit->map_binding, rq, dk::CarefulWriteBarrierPolicy::trust_forced_writes);
  }
  ~UserWriter() {
    sink.reset();
    if (device.is_open()) (void)device.Close();
  }
};

// One loop session (4 ledger records and a transaction): drives the LOOP's own system allocations (ledger / TIP chain growth) through its production sink.
bool LoopSession(srv::NativeDatabaseLoop& loop, const srv::NativeLoopGrowthKit& kit) {
  const auto id = [] { return *scratchbird::core::uuid::IssueRuntimeIdentityV7(); };
  srv::NativeLoopSessionOpenRequest r;
  r.connection_uuid = id();
  r.session_uuid = id();
  r.attachment_uuid = id();
  const auto now = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  r.connection.opened_at_utc_ns = now;
  r.connection.transport = pg::LedgerTransport::in_process;
  r.session.principal_uuid = kit.service_principal_uuid;
  r.session.settings.isolation_profile = 1;
  r.session.opened_at_utc_ns = now;
  const auto session = r.session_uuid;
  const auto opened = loop.SubmitOpenSession(std::move(r)).get();
  if (!opened.ok()) return false;
  srv::NativeLoopSessionEndRequest e;
  e.session_uuid = session;
  e.reason = pg::LedgerEndReason::closed_by_client;
  return loop.SubmitEndSession(e).get().ok();
}

// ---- test sinks -------------------------------------------------------------------------------------------------------------------------
// Forwards everything; sleeps in the first `slow_calls` ExtendTo calls (the T-proof method); optionally fails the Sync that follows the page-zero body write
// (the write itself reaches the file: an UNCERTAIN effect that did commit).
class ScriptSink final : public dk::CarefulWriteSink {
 public:
  struct Script {
    std::chrono::milliseconds extend_sleep{0};
    int slow_calls = 0;           // only the first n ExtendTo calls sleep; -1 = every call
    bool fail_sync_after_page_zero_once = false;
  };
  ScriptSink(dk::CarefulWriteSink& inner, Script script, std::shared_ptr<std::atomic<int>> calls, std::shared_ptr<std::atomic<bool>> fired)
      : inner_(inner), script_(script), calls_(std::move(calls)), fired_(std::move(fired)) {}
  dk::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override {
    const auto r = inner_.WriteAt(o, b);
    if (script_.fail_sync_after_page_zero_once && b.size() == 384 && !fired_->load()) armed_ = true;
    return r;
  }
  dk::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override { return inner_.ReadAt(o, b); }
  dk::BoundedIoResult Sync() override {
    if (armed_ && !fired_->exchange(true)) {
      armed_ = false;
      (void)inner_.Sync();
      dk::BoundedIoResult r;
      r.operation = dk::BoundedIoOperation::sync;
      r.error = dk::BoundedIoError::native_failure;
      r.native_error = 5;
      return r;
    }
    return inner_.Sync();
  }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
  dk::CarefulExtendResult ExtendTo(u64 n, dk::CarefulExtendReservation r) noexcept override {
    const int call = calls_->fetch_add(1);
    if (script_.extend_sleep.count() > 0 && (script_.slow_calls < 0 || call < script_.slow_calls)) std::this_thread::sleep_for(script_.extend_sleep);
    return inner_.ExtendTo(n, r);
  }
  dk::CarefulSizeResult ObserveSize() noexcept override { return inner_.ObserveSize(); }
  dk::CarefulTruncateResult TruncateTo(u64 n) noexcept override { return inner_.TruncateTo(n); }

 private:
  dk::CarefulWriteSink& inner_;
  Script script_;
  std::shared_ptr<std::atomic<int>> calls_;
  std::shared_ptr<std::atomic<bool>> fired_;
  bool armed_ = false;
};
void InstallScript(ScriptSink::Script script, std::shared_ptr<std::atomic<int>> calls = std::make_shared<std::atomic<int>>(0),
                   std::shared_ptr<std::atomic<bool>> fired = std::make_shared<std::atomic<bool>>(false)) {
  srv::SetNativeAgentSinkWrapperForTest([script, calls, fired](dk::CarefulWriteSink& inner) -> std::unique_ptr<dk::CarefulWriteSink> {
    return std::make_unique<ScriptSink>(inner, script, calls, fired);
  });
}

// A gate a test closes to hold a growth worker at a named phase, and opens again.
struct Gate {
  std::mutex m;
  std::condition_variable cv;
  bool closed = false;
  int entered = 0;
};
std::shared_ptr<Gate> HoldAt(const char* phase_name) {
  auto gate = std::make_shared<Gate>();
  {
    std::lock_guard lock(gate->m);
    gate->closed = true;
  }
  const std::string phase = phase_name;
  srv::SetNativeAgentPhaseHookForTest([gate, phase](const char* p) {
    if (phase != p) return;
    std::unique_lock lock(gate->m);
    ++gate->entered;
    gate->cv.notify_all();
    gate->cv.wait(lock, [&] { return !gate->closed; });
  });
  return gate;
}
void Open(const std::shared_ptr<Gate>& g) {
  {
    std::lock_guard lock(g->m);
    g->closed = false;
  }
  g->cv.notify_all();
}
bool Entered(const std::shared_ptr<Gate>& g, int n = 1) {
  std::lock_guard lock(g->m);
  return g->entered >= n;
}

// ---- observations -----------------------------------------------------------------------------------------------------------------------
srv::NativeGrowthRunRecord LastRun(const srv::NativeL5Controller& c, const std::string& outcome) {
  const auto snap = c.Snapshot();
  for (auto it = snap.runs.rbegin(); it != snap.runs.rend(); ++it)
    if (it->outcome == outcome && it->trigger != "page_manager_reconcile") return *it;
  return {};
}
std::size_t CountRuns(const srv::NativeL5Controller& c, const std::string& outcome) {
  std::size_t n = 0;
  for (const auto& r : c.Snapshot().runs)
    if (r.outcome == outcome && r.trigger != "page_manager_reconcile") ++n;
  return n;
}
u64 FileBytes(const std::string& path) { return gr::FileLength(path); }
// SB_LATENCY_RATIO_RELATIVE_CRITERION (owner exception 2026-12-05): see proof_r0_growth_threads.cpp.
double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[static_cast<std::size_t>(p * static_cast<double>(v.size() - 1))];
}
// NEW thresholds (see proof_r0_growth_threads.cpp: 1/20 and 1/8 failed at 80 ms medians under -j3 load, where each allocation's sync took 80 ms): median < window/4, p90 <
// window/2, ceiling max < window; AND far below the control measured in the same run (median < control median/4, p90 < control median/2).
bool RelativeLatencyCriterion(double median, double p90, double max, double window) { return window > 0 && median < window / 4 && p90 < window / 2 && max < window; }
bool FarBelowControl(double median, double p90, double control_median) { return median < control_median / 4 && p90 < control_median / 2; }
// The file is read RAW (pread, no ownership): a served database is flock-owned by the server, so the proof's own readers never open it with the engine's
// device. Page zero decodes with the production codec from the file's own bytes.
std::optional<dk::FilespacePageZero> RawPageZero(const std::string& path) {
  if (!g_page_size) return std::nullopt;
  gr::Bytes bytes;
  const auto region = dk::FilespacePageZeroRegionBytes(g_page_size);
  if (!gr::PRead(path, 0, bytes, region)) return std::nullopt;
  const auto decoded = dk::DecodeFilespacePageZero(bytes.data(), bytes.size(), nullptr);
  if (!decoded.ok()) return std::nullopt;
  return *decoded.record;
}
gr::OracleChain Oracle(const std::string& path, u64 total, std::uint32_t P) {
  const auto zero = RawPageZero(path);
  if (!zero) {
    gr::OracleChain out;
    out.error = "page zero unreadable";
    return out;
  }
  u64 root = 0;
  for (const auto& r : zero->roots)
    if (r.kind == 3) root = r.page_number;
  return gr::OracleReadChain(path, P, root, total);
}
u64 PageZeroTotal(const std::string& path) {
  const auto zero = RawPageZero(path);
  return zero ? zero->total_pages : 0;
}
void EmitRun(const std::string& tag, const srv::NativeGrowthRunRecord& r) {
  Line(tag, "trigger=" + r.trigger + " lane=" + r.lane + " outcome=" + r.outcome + " code=" + r.code + " old_total=" + Num(r.grow.old_total_pages) +
                " new_total=" + Num(r.grow.new_total_pages) + " pages=" + Num(r.grow.pages_added) + " maps=" + Num(r.grow.map_pages_added) + " bytes=" +
                Num(r.grow.bytes_added) + " tail_discarded=" + Num(r.grow.tail_bytes_discarded) + " chunks=" + Num(r.grow.extend_chunks) + " syncs=" +
                Num(r.grow.syncs) + " committed=" + Num(r.grow.committed) + " uncertain=" + Num(r.grow.uncertain_effect) + " fcma_thread=" +
                Hash(r.fcma_thread) + " worker_thread=" + Hash(r.worker_thread) + " free_seen=" + Num(r.free_pages_seen) + " lw=" + Num(r.low_water_pages) +
                " reserve=" + Num(r.reserve_pages) + " principal=" + Hex(r.principal_uuid) + " worker_txn=" + Num(r.worker_txn_order) + " txn_committed=" +
                Num(r.worker_txn_committed) + " session_ended=" + Num(r.worker_session_ended) + " reconciled=" + Num(r.reconciled_index) + " txn_code=" +
                r.transaction_code);
}

srv::NativeL5Options BaseOptions(const std::string& path) {
  srv::NativeL5Options o;
  o.database_path = path;
  o.timer_enabled = false;
  return o;
}
// "every allocation is a low-water event": the table values the manual-clock scenarios use (data, not code)
void EveryAllocationIsLowWater(srv::NativeGrowthPolicyTable& p) {
  p.low_water_ratio = 1e9;
  p.minimum_free_percent = 100;
}
std::unique_ptr<srv::NativeL5Controller> StartController(Served& s, srv::NativeL5Options o) {
  std::string error;
  auto c = srv::NativeL5Controller::Start(s.loop, std::move(o), &error);
  Check(c != nullptr, "the L5 controller starts: " + error);
  if (c) Check(WaitFor([&] { return c->Snapshot().pama_ended >= 1; }, 20000), "PAMA's first reconciliation ends");
  return c;
}

// ==========================================================================================================================================
int Lowwater(Served& s, bool slow) {
  const std::uint32_t P = s.loop->BuildGrowthKit()->page_size_bytes;
  const auto kit = s.loop->BuildGrowthKit();
  Check(kit != nullptr, "the growth kit");
  if (!kit) return 1;
  if (slow) InstallScript({std::chrono::milliseconds(300), 2});
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  const auto& policy = srv::NativeGrowthPolicyTable{};
  const u64 total0 = kit->index->total_pages(), free0 = kit->index->free_count(), lw = kit->index->low_water_pages(), reserve = kit->index->reserve_pages();
  Line("init", "page_size=" + Num(P) + " total=" + Num(total0) + " free=" + Num(free0) + " low_water=" + Num(lw) + " reserve=" + Num(reserve) +
                   " increment_pages=" + Num(policy.IncrementPages(P)) + " file_bytes=" + Num(FileBytes(s.path)));
  Check(free0 > lw, "the fixture's free count is above the low-water mark at open (no growth at open): free=" + Num(free0) + " lw=" + Num(lw));
  Check(free0 > reserve, "the fixture's free count is above the reserve at open");
  Check(lw > reserve, "the low-water mark is above the reserve");
  Check(CountRuns(*ctrl, "grown") == 0 && FileBytes(s.path) == total0 * P, "no growth at open: the file is exactly what page zero declares");

  UserWriter user;
  Check(user.Open(kit, s.path), "the user writer opens its own descriptor");
  const auto user_thread = std::this_thread::get_id();
  struct Sample { std::int64_t begin_us; std::int64_t us; bool ok; };
  std::vector<Sample> samples;
  const auto now_us = [] { return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count(); };
  // phase 1: unpaced allocations until the low-water mark is crossed (the allocation envelope posts)
  u64 allocated = 0;
  while (kit->index->free_count() > lw && allocated < total0 * 2) {
    const auto r = user.Alloc();
    Check(r.ok(), "a user allocation succeeds above the reserve");
    if (!r.ok()) return 1;
    ++allocated;
  }
  // phase 2: paced allocations (the T-proof method) until the growth is done; only while safely above the reserve
  const auto stop_at = Clock::now() + std::chrono::seconds(60);
  while (CountRuns(*ctrl, "grown") == 0 && Clock::now() < stop_at) {
    if (kit->index->free_count() > kit->index->reserve_pages() + 2) {
      const auto t0 = now_us();
      const auto r = user.Alloc();
      samples.push_back({t0, now_us() - t0, r.ok()});
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(slow ? 40 : 10));
  }
  Check(CountRuns(*ctrl, "grown") == 1, "exactly one growth by the agent");
  const auto grown = LastRun(*ctrl, "grown");
  EmitRun("growth", grown);
  Line("threads", "user=" + Hash(user_thread) + " loop=" + Hash(s.loop->thread_id()) + " l5=" + Hash(ctrl->l5_thread_id()) + " fcma=" + Hash(grown.fcma_thread) +
                      " worker=" + Hash(grown.worker_thread));
  Check(grown.worker_thread != user_thread && grown.worker_thread != s.loop->thread_id() && grown.fcma_thread != user_thread &&
            grown.fcma_thread != s.loop->thread_id() && ctrl->l5_thread_id() != user_thread && ctrl->l5_thread_id() != s.loop->thread_id(),
        "the growth ran on an agent thread: never the user's thread, never the loop's thread");
  Check(grown.worker_thread != grown.fcma_thread && grown.fcma_thread != ctrl->l5_thread_id(), "L5, FCMA and the L4 worker are three different threads");
  Check(grown.lane == "urgent" && grown.trigger == "low_water", "the PAMA envelope's capacity_extend ran on the urgent lane: lane=" + grown.lane + " trigger=" + grown.trigger);
  Check(grown.grow.pages_added == policy.IncrementPages(P), "the growth is the policy increment (pages nearest 10 MiB): " + Num(grown.grow.pages_added));
  Check(grown.grow.new_total_pages == total0 + policy.IncrementPages(P), "the new total is the old total plus the increment");
  Check(PageZeroTotal(s.path) == grown.grow.new_total_pages, "page zero (read from the file) declares the new total");
  Check(FileBytes(s.path) == grown.grow.new_total_pages * P, "the file is exactly the new total long");
  Check(!grown.principal_uuid.is_nil() && grown.worker_txn_order != 0 && grown.worker_txn_committed && grown.worker_session_ended,
        "the worker ran in its own short transaction (internal session record) and committed and ended it: txn=" + Num(grown.worker_txn_order) +
            " code=" + grown.transaction_code);
  const auto oracle = Oracle(s.path, grown.grow.new_total_pages, P);
  Check(oracle.ok(), "the file's allocation chain verifies after the growth: " + oracle.error);

  // latency during the growth window
  const auto window_us = grown.ended_us - grown.started_us;
  std::int64_t max_us = 0;
  std::size_t in_window = 0, refused = 0;
  for (const auto& sample : samples) {
    if (!sample.ok) ++refused;
    if (sample.begin_us >= grown.started_us && sample.begin_us <= grown.ended_us) {
      ++in_window;
      max_us = std::max(max_us, sample.us);
    }
  }
  Line("latency", "window_us=" + Num(static_cast<u64>(window_us)) + " allocations_in_window=" + Num(in_window) + " max_alloc_us=" + Num(static_cast<u64>(max_us)) +
                      " refused=" + Num(refused) + " slow=" + Num(slow));
  Check(refused == 0, "no user allocation was refused while the growth ran (a background allocator keeps allocating)");
  if (slow) {
    Check(in_window >= 3, "at least three user allocations ran inside the slow growth window");
    // SB_LATENCY_RATIO_RELATIVE_CRITERION (owner exception 2026-12-05; see proof_r0_growth_threads.cpp).
    // OLD: Check(window_us > 400'000 && max_us * 4 < window_us, "the longest user allocation inside the window is under a quarter of it").
    // NEW: the MEDIAN and P90 of the in-window allocation latencies are below window/4 and window/2 and far below the control's (below); the old absolute bound is kept as a fail-high ceiling (the longest is
    // below the whole window: only a real stall trips it). The control below (a growth-like hold of the allocation mutex) must FAIL the same criterion.
    std::vector<double> inside_us;
    for (const auto& sample : samples)
      if (sample.begin_us >= grown.started_us && sample.begin_us <= grown.ended_us) inside_us.push_back(static_cast<double>(sample.us));
    const double med = Percentile(inside_us, 0.5), p90 = Percentile(inside_us, 0.9);
    Line("latency_relative", "median_us=" + Num(static_cast<u64>(med)) + " p90_us=" + Num(static_cast<u64>(p90)) + " max_us=" + Num(static_cast<u64>(max_us)) + " window_us=" + Num(static_cast<u64>(window_us)));
    Check(window_us > 400'000 && RelativeLatencyCriterion(med, p90, static_cast<double>(max_us), static_cast<double>(window_us)),
          "the in-window user allocations do not wait for the growth: median=" + Num(static_cast<u64>(med)) + " us < window/4, p90=" + Num(static_cast<u64>(p90)) + " us < window/2, longest=" +
              Num(static_cast<u64>(max_us)) + " us < the window (" + Num(static_cast<u64>(window_us)) + " us)");
    // The CONTROL: a growth on the user's lock. Hold the allocation mutex for 300 ms while another thread allocates; its blocked allocation(s) must FAIL the criterion.
    {
      UserWriter probe;
      Check(probe.Open(kit, s.path), "the control's allocator opens");
      std::atomic<bool> stop{false};
      std::vector<std::pair<std::int64_t, std::int64_t>> calls;  // begin, end (steady-clock us)
      std::thread allocator([&] {
        while (!stop.load()) {
          const auto b = Clock::now();
          const auto r = probe.Alloc();
          const auto e = Clock::now();
          if (!r.ok()) break;
          calls.emplace_back(std::chrono::duration_cast<std::chrono::microseconds>(b.time_since_epoch()).count(), std::chrono::duration_cast<std::chrono::microseconds>(e.time_since_epoch()).count());
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      std::int64_t hold_begin = 0, hold_end = 0;
      {
        auto held = kit->index->LockAllocation();
        hold_begin = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        hold_end = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      stop.store(true);
      allocator.join();
      std::vector<double> overlapping;
      for (const auto& c : calls)
        if (c.second > hold_begin && c.first < hold_end) overlapping.push_back(static_cast<double>(c.second - c.first));
      const double control_window = static_cast<double>(hold_end - hold_begin);
      const double cmed = Percentile(overlapping, 0.5), cp90 = Percentile(overlapping, 0.9), cmax = overlapping.empty() ? 0 : *std::max_element(overlapping.begin(), overlapping.end());
      Line("latency_control", "overlapping=" + Num(overlapping.size()) + " median_us=" + Num(static_cast<u64>(cmed)) + " window_us=" + Num(static_cast<u64>(control_window)));
      Check(!overlapping.empty() && !RelativeLatencyCriterion(cmed, cp90, cmax, control_window),
            "the control (the allocation mutex held 300 ms) FAILS the relative criterion: the criterion can fail (median " + Num(static_cast<u64>(cmed)) + " us vs window/4 " +
                Num(static_cast<u64>(control_window / 4)) + " us)");
      Check(FarBelowControl(med, p90, cmed), "the in-window allocations are far below the control measured in this run: median " + Num(static_cast<u64>(med)) + " us < control median/4 " +
                                                  Num(static_cast<u64>(cmed / 4)) + " us, p90 " + Num(static_cast<u64>(p90)) + " us < control median/2 " + Num(static_cast<u64>(cmed / 2)) + " us");
    }
  }

  // the NEW pages are allocatable and writable through the LOOP's production sink (a page past the old total)
  // consume every free page below the old total with user allocations; the next page returned is past it
  u64 first_new = 0;
  for (u64 i = 0; i < grown.grow.new_total_pages && first_new == 0; ++i) {
    const auto r = user.Alloc();
    if (!r.ok()) break;
    if (r.page_number >= grown.grow.old_total_pages) first_new = r.page_number;
  }
  Check(first_new >= grown.grow.old_total_pages && first_new != 0, "a user allocation returns a page past the old total: " + Num(first_new));
  const auto before = Oracle(s.path, grown.grow.new_total_pages, P);
  const u64 free_before = kit->index->free_count();
  unsigned sessions = 0;
  bool loop_ok = true;
  while (kit->index->free_count() == free_before && sessions < 4000 && loop_ok) {
    loop_ok = LoopSession(*s.loop, *kit);
    ++sessions;
  }
  const auto after = Oracle(s.path, grown.grow.new_total_pages, P);
  Line("loopdoor", "sessions=" + Num(sessions) + " free_before=" + Num(free_before) + " free_after=" + Num(kit->index->free_count()) + " allocated_before=" +
                       Num(before.allocated_live) + " allocated_after=" + Num(after.allocated_live));
  Check(loop_ok && kit->index->free_count() < free_before && after.allocated_live > before.allocated_live,
        "the loop's own (system) allocation through its production sink took a page of the grown region (all older pages were allocated)");
  Check(after.ok(), "the allocation chain still verifies after the loop wrote into the grown region: " + after.error);

  // shutdown drains the agents
  const auto t0 = Clock::now();
  ctrl->Stop();
  const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
  const auto snap = ctrl->Snapshot();
  Line("stop", "stop_ms=" + Num(static_cast<u64>(stop_ms)) + " running=" + Num(snap.running) + " fcma_started=" + Num(snap.fcma_started) + " fcma_ended=" +
                   Num(snap.fcma_ended) + " worker_started=" + Num(snap.worker_started) + " worker_ended=" + Num(snap.worker_ended) + " pama_started=" +
                   Num(snap.pama_started) + " pama_ended=" + Num(snap.pama_ended));
  Check(!snap.running && snap.fcma_started == snap.fcma_ended && snap.worker_started == snap.worker_ended && snap.pama_started == snap.pama_ended,
        "every agent that started has ended");
  Check(WaitFor(AgentThreadsGone, 3000), "no agent thread is left after Stop: " + ThreadNames());
  const u64 bytes_after_stop = FileBytes(s.path);
  for (int i = 0; i < 5; ++i) (void)user.Alloc();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  Check(FileBytes(s.path) == bytes_after_stop && kit->mailbox->pending() <= 1, "no growth after Stop (the file did not change)");
  Line("final", "file_bytes=" + Num(FileBytes(s.path)) + " page_zero_total=" + Num(PageZeroTotal(s.path)));
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
int UrgentRefused(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  auto gate = HoldAt("before_grow");
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  const u64 total0 = kit->index->total_pages(), reserve = kit->index->reserve_pages();
  UserWriter user;
  Check(user.Open(kit, s.path), "user writer");
  // (a) burst to the reserve: the next USER allocation is refused AT ONCE (never waits for growth)
  std::string refusal;
  std::int64_t refusal_us = -1;
  u64 allocated = 0;
  for (; allocated < total0 * 2; ++allocated) {
    const auto t0 = Clock::now();
    const auto r = user.Alloc();
    if (!r.ok()) {
      refusal = pg::AllocationWriteErrorName(r.error);
      refusal_us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count();
      break;
    }
  }
  Line("refusal", "allocated=" + Num(allocated) + " error=" + refusal + " refusal_us=" + Num(static_cast<u64>(refusal_us)) + " free=" + Num(kit->index->free_count()) +
                      " reserve=" + Num(reserve) + " worker_held=" + Num(Entered(gate)));
  Check(refusal == "reserve_reached", "a user allocation at the reserve is refused with the specific reserve_reached: " + refusal);
  Check(refusal_us >= 0 && refusal_us < 100'000, "the refusal returned within one loop turn (it never waited for the growth): " + Num(static_cast<u64>(refusal_us)) + " us");
  Check(WaitFor([&] { return Entered(gate); }, 20000), "the growth worker started (held at before_grow) while the user was refused");
  // a SYSTEM allocation (the loop's session/TIP chain growth) still succeeds from the reserve
  const u64 free_at_refusal = kit->index->free_count();
  unsigned sessions = 0;
  bool loop_ok = true;
  while (kit->index->free_count() == free_at_refusal && sessions < 4000 && loop_ok) {
    loop_ok = LoopSession(*s.loop, *kit);
    ++sessions;
  }
  Check(loop_ok && kit->index->free_count() < free_at_refusal, "a SYSTEM allocation (the loop's chain growth) still succeeds from the reserve: sessions=" + Num(sessions));
  // (b) priority lane: a normal post then an urgent post for the same filespace; the urgent one wins the slot
  pg::GrowthMailRequest normal;
  normal.filespace_uuid = kit->filespace_uuid;
  normal.lane = pg::GrowthLane::normal;
  normal.reason = pg::GrowthReason::low_water;
  const auto first = kit->mailbox->Post(normal);
  pg::GrowthMailRequest urgent = normal;
  urgent.lane = pg::GrowthLane::urgent;
  urgent.reason = pg::GrowthReason::allocation_refused;
  const auto second = kit->mailbox->Post(urgent);
  pg::GrowthLane lane = pg::GrowthLane::normal;
  const bool peeked = kit->mailbox->PeekLane(lane);
  Line("lanes", "first=" + Num(static_cast<unsigned>(first)) + " second=" + Num(static_cast<unsigned>(second)) + " lane=" + Num(static_cast<unsigned>(lane)));
  Check(peeked && lane == pg::GrowthLane::urgent, "a higher lane replaces a lower one on the one outstanding request of the filespace");
  // release the stall: the growth completes; the pending urgent request is then taken
  Open(gate);
  Check(WaitFor([&] { return CountRuns(*ctrl, "grown") >= 1; }, 60000), "the held growth completes");
  const auto grown = LastRun(*ctrl, "grown");
  EmitRun("growth", grown);
  Check(grown.grow.new_total_pages == total0 + srv::NativeGrowthPolicyTable{}.IncrementPages(P), "the growth is the policy increment");
  Check(WaitFor([&] { return ctrl->Snapshot().posts_taken >= 2; }, 20000), "the pending urgent request is taken after the cooldown");
  Check(WaitFor([&] { return ctrl->Snapshot().fcma_ended >= 2; }, 20000), "its FCMA run ends");
  const auto snap = ctrl->Snapshot();
  bool urgent_second = false;
  for (const auto& r : snap.runs)
    if (r.trigger != "page_manager_reconcile" && r.outcome != "grown" && r.lane == "urgent") urgent_second = true;
  Check(urgent_second, "the second FCMA run carried the urgent lane");
  // (c) the retried user allocation succeeds
  Check(user.Alloc().ok(), "the retried user allocation succeeds after the growth");
  ctrl->Stop();
  Check(WaitFor(AgentThreadsGone, 3000), "no agent thread is left");
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
int Cooldown(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages();
  const u64 inc = srv::NativeGrowthPolicyTable{}.IncrementPages(P);
  auto clock = std::make_shared<srv::ManualAgentClock>();
  auto o = BaseOptions(s.path);
  o.clock = clock;
  EveryAllocationIsLowWater(o.policy);
  o.policy.max_total_bytes = (total0 + 3 * inc) * P;  // the fourth growth is refused: the policy maximum
  auto ctrl = StartController(s, o);
  if (!ctrl) return 1;
  UserWriter user;
  Check(user.Open(kit, s.path), "user writer");
  const auto settle = [&](u64 grown_runs, u64 pama_runs) {
    return WaitFor([&] { const auto sn = ctrl->Snapshot(); return CountRuns(*ctrl, "grown") >= grown_runs && sn.pama_ended >= pama_runs && sn.fcma_started == sn.fcma_ended; }, 60000);
  };
  // 1: the first event grows at once
  Check(user.Alloc().ok(), "allocation #1");
  Check(settle(1, 2), "growth #1 completed (and PAMA reconciled)");
  Check(PageZeroTotal(s.path) == total0 + inc, "growth #1: total + increment");
  // 2: a second event inside the success cooldown is DEFERRED (clock injected: no sleeping)
  Check(user.Alloc().ok(), "allocation #2");
  Check(WaitFor([&] { return ctrl->Snapshot().deferred_by_cooldown >= 1; }, 5000), "the second event is deferred by the success cooldown");
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  Check(PageZeroTotal(s.path) == total0 + inc && ctrl->Snapshot().fcma_started == 1, "no second growth inside the cooldown");
  clock->AdvanceUs(1'000'001);
  Check(settle(2, 3), "after the cooldown the deferred event executes: growth #2");
  Check(PageZeroTotal(s.path) == total0 + 2 * inc, "growth #2: total + 2 x increment");
  // 3: an EMERGENCY (free <= reserve) bypasses the success cooldown
  kit->index->SetReservePages(kit->index->free_count() + 1);
  const auto refused = user.Alloc();
  Check(!refused.ok() && refused.error == pg::AllocationWriteError::reserve_reached, "an allocation at the reserve is refused (urgent post)");
  Check(settle(3, 4), "the emergency ran without the clock advancing: growth #3 inside the success cooldown");
  Check(PageZeroTotal(s.path) == total0 + 3 * inc, "growth #3: total + 3 x increment (the emergency bypassed the cooldown)");
  // 4: the policy maximum refuses; the refusal back-off defers further events; a command bypasses it only with the flag
  clock->AdvanceUs(1'000'001);
  Check(user.Alloc().ok(), "allocation #4 (a new low-water event)");
  Check(WaitFor([&] { return CountRuns(*ctrl, "refused") >= 1; }, 60000), "growth #4 is refused");
  const auto at_max = LastRun(*ctrl, "refused");
  EmitRun("refused", at_max);
  Check(at_max.code == "STORAGE.GROWTH.AT_MAXIMUM", "the refusal is the specific STORAGE.GROWTH.AT_MAXIMUM: " + at_max.code);
  Check(WaitFor([&] { return ctrl->Snapshot().fcma_started == ctrl->Snapshot().fcma_ended; }, 5000), "FCMA ended");
  // The low-water latch posts ONCE per crossing and only a growth (or PAMA's reconciliation) re-arms it: after a refused growth the envelope stays quiet by design
  // (no spam of a refused request); re-arming here is PAMA's reconciliation re-installing the envelope, and the next allocation is a new event.
  kit->index->SetLowWaterPages(kit->index->low_water_pages());
  Check(user.Alloc().ok(), "allocation #5 (another event)");
  clock->AdvanceUs(2'000'000);
  Check(WaitFor([&] { return ctrl->Snapshot().deferred_by_backoff >= 1; }, 5000), "the event is deferred by the refusal back-off");
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] {
          for (const auto& r : ctrl->Snapshot().runs)
            if (r.code == "AGENT.COOLDOWN_ACTIVE") return true;
          return false;
        }, 5000),
        "a manual command during the back-off is refused AGENT.COOLDOWN_ACTIVE without the flag");
  const std::size_t refused_before = CountRuns(*ctrl, "refused");
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
  Check(WaitFor([&] { return CountRuns(*ctrl, "refused") > refused_before + 0 && ctrl->Snapshot().fcma_started == ctrl->Snapshot().fcma_ended; }, 30000),
        "the command with ignore_cooldown bypasses the back-off (and is refused at the maximum)");
  clock->AdvanceUs(61'000'000);
  Check(WaitFor([&] { return ctrl->Snapshot().posts_taken >= 5; }, 30000), "after the back-off the deferred event is taken");
  Check(PageZeroTotal(s.path) == total0 + 3 * inc, "the file did not grow past the policy maximum");
  Line("counters", "deferred_by_cooldown=" + Num(ctrl->Snapshot().deferred_by_cooldown) + " deferred_by_backoff=" + Num(ctrl->Snapshot().deferred_by_backoff) +
                       " refused_runs=" + Num(CountRuns(*ctrl, "refused")) + " total=" + Num(PageZeroTotal(s.path)));
  ctrl->Stop();
  Check(WaitFor(AgentThreadsGone, 3000), "no agent thread is left");
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
int Timer(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages();
  auto clock = std::make_shared<srv::ManualAgentClock>();
  auto o = BaseOptions(s.path);
  o.clock = clock;
  o.timer_enabled = true;
  auto ctrl = StartController(s, o);
  if (!ctrl) return 1;
  const u64 file0 = FileBytes(s.path);
  Check(ctrl->Snapshot().fcma_started == 0, "the timer has not fired at open: no FCMA run, no growth, the file is unchanged");
  clock->AdvanceUs(900'000'001);  // the 900 s timer (policy data)
  Check(WaitFor([&] { return ctrl->Snapshot().timer_runs >= 1 && ctrl->Snapshot().fcma_ended >= 1; }, 30000), "the 900 s timer started FCMA (after PAMA refreshed the metric) and it ended");
  const auto run = LastRun(*ctrl, "no_action");
  EmitRun("timer_run", run);
  Check(run.trigger == "timer" && run.outcome == "no_action", "above the low-water mark the timer run is no_action: " + run.outcome + " " + run.code);
  Check(FileBytes(s.path) == file0 && PageZeroTotal(s.path) == total0, "no_action changed nothing");
  Check(ctrl->Snapshot().entries[1].state == "ended", "FCMA ended after its run (no pause: start, work, end)");
  // a second timer period with every allocation a low-water event: the timer run grows ahead
  ctrl->Stop();
  (void)P;
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
int Lifecycle(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages();
  const u64 inc = srv::NativeGrowthPolicyTable{}.IncrementPages(P);
  auto clock = std::make_shared<srv::ManualAgentClock>();
  auto o = BaseOptions(s.path);
  o.clock = clock;
  o.policy.max_runtime_us = 10'000'000;
  o.policy.cancel_grace_us = 5'000'000;
  auto ctrl = StartController(s, o);
  if (!ctrl) return 1;
  // (b) deadline monitor: a SLOW growth (every extension chunk sleeps), the manual clock passes the deadline, L5 sends the cooperative cancel, the grower stops
  //     before page zero's write, the file stays valid, and L5 restarts the run by policy.
  auto started_gate = std::make_shared<std::atomic<int>>(0);
  srv::SetNativeAgentPhaseHookForTest([started_gate](const char* p) {
    if (std::strcmp(p, "before_grow") == 0) started_gate->fetch_add(1);
  });
  auto calls = std::make_shared<std::atomic<int>>(0);
  InstallScript({std::chrono::milliseconds(150), 12}, calls);  // the first twelve extension chunks sleep: the first (cancelled) run only
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] { return started_gate->load() >= 1; }, 30000), "the growth worker is inside its growth");
  Check(WaitFor([&] { return calls->load() >= 1; }, 30000), "the slow extension is under way");
  clock->AdvanceUs(11'000'000);  // past the FCMA deadline
  Check(WaitFor([&] { return CountRuns(*ctrl, "cancelled") >= 1; }, 60000), "the run was cancelled cooperatively by the deadline monitor");
  const auto cancelled = LastRun(*ctrl, "cancelled");
  EmitRun("cancelled", cancelled);
  Check(cancelled.code == "STORAGE.GROWTH.CANCELLED", "the cancelled growth carries its own code: " + cancelled.code);
  Check(ctrl->Snapshot().cancels_sent == 1, "exactly one cooperative cancel was sent");
  Check(PageZeroTotal(s.path) == total0 && !cancelled.grow.committed, "the cancelled growth published nothing: page zero declares the old total");
  const auto oracle = Oracle(s.path, total0, P);
  Check(oracle.ok(), "the file is valid after the cancelled growth (old total + an ignorable tail): " + oracle.error);
  // restart by policy: back-off (1 s), then the run starts again (restart count + 1)
  clock->AdvanceUs(1'000'001);
  Check(WaitFor([&] { return ctrl->Snapshot().restarts >= 1; }, 30000), "L5 restarted the agent by policy (restart count 1)");
  Check(WaitFor([&] { return CountRuns(*ctrl, "grown") >= 1; }, 60000), "the restarted run completed the growth");
  const auto grown = LastRun(*ctrl, "grown");
  EmitRun("restarted_growth", grown);
  Check(grown.grow.new_total_pages == total0 + inc && PageZeroTotal(s.path) == total0 + inc, "the restarted growth is the policy increment (never doubled)");
  Check(grown.grow.tail_bytes_discarded > 0 || grown.grow.file_bytes_before >= total0 * P, "the cancelled run's tail was discarded or ignored by the next growth");
  // (d) parentage: the worker is FCMA's, never L5's
  const auto snap = ctrl->Snapshot();
  Line("parentage", "l5=" + Hex(snap.entries[0].instance_uuid) + " fcma=" + Hex(snap.entries[1].instance_uuid) + " worker_parent=" + Hex(snap.entries[3].parent_uuid) +
                        " starts_fcma=" + Num(snap.entries[1].starts) + " restarts_fcma=" + Num(snap.entries[1].restarts));
  Check(snap.entries[3].parent_uuid == grown.fcma_instance && snap.entries[3].parent_uuid != snap.entries[0].instance_uuid && !snap.entries[3].parent_uuid.is_nil(),
        "the growth worker's parent is the FCMA instance that ran it, never L5");
  ctrl->Stop();
  Check(WaitFor(AgentThreadsGone, 3000), "no agent thread is left");
  return 0;
}


// (c) not draining: a worker that ignores the cancel; after the grace L5 marks it not draining (never forces it).
int NotDraining(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  auto clock = std::make_shared<srv::ManualAgentClock>();
  auto o = BaseOptions(s.path);
  o.clock = clock;
  o.policy.max_runtime_us = 10'000'000;
  o.policy.cancel_grace_us = 5'000'000;
  auto ctrl = StartController(s, o);
  if (!ctrl) return 1;
  const auto snap = ctrl->Snapshot();
  const auto hold = HoldAt("before_grow");
  InstallScript({});
  const u64 drain_before = snap.drain_timeouts;
  clock->AdvanceUs(2'000'000);  // past the success cooldown
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
  Check(WaitFor([&] { return Entered(hold); }, 30000), "the worker is held at before_grow (it ignores cancel there)");
  clock->AdvanceUs(11'000'000);
  Check(WaitFor([&] { return ctrl->Snapshot().cancels_sent >= 1; }, 30000), "the deadline monitor sent the cancel");
  clock->AdvanceUs(6'000'000);
  Check(WaitFor([&] { return ctrl->Snapshot().drain_timeouts >= drain_before + 1; }, 30000), "after the grace L5 marked the agent not draining (drain timeout, no forced stop)");
  Check(ctrl->Snapshot().entries[1].abandoned, "the FCMA entry is flagged not draining");
  Open(hold);  // the cooperative worker now sees the flag and returns
  Check(WaitFor([&] { return ctrl->Snapshot().fcma_started == ctrl->Snapshot().fcma_ended; }, 60000), "the held agent ended cooperatively once released");
  ctrl->Stop();
  Check(WaitFor(AgentThreadsGone, 3000), "no agent thread is left");
  return 0;
}

// (e) a worker that throws: the thread ends failed, FCMA reports it, L5 restarts by policy with back-off.
int RestartFailed(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 inc = srv::NativeGrowthPolicyTable{}.IncrementPages(P);
  auto clock = std::make_shared<srv::ManualAgentClock>();
  auto o = BaseOptions(s.path);
  o.clock = clock;
  auto ctrl = StartController(s, o);
  if (!ctrl) return 1;
  // (e) a worker that throws: the thread ends failed, FCMA reports it, L5 restarts by policy with back-off
  auto thrown = std::make_shared<std::atomic<int>>(0);
  srv::SetNativeAgentPhaseHookForTest([thrown](const char* p) {
    if (std::strcmp(p, "before_grow") == 0 && thrown->fetch_add(1) == 0) throw std::runtime_error("injected worker failure");
  });
  const u64 restarts_before = ctrl->Snapshot().restarts;
  const u64 total_now = PageZeroTotal(s.path);
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
  Check(WaitFor([&] { return CountRuns(*ctrl, "failed") >= 1; }, 30000), "the injected worker failure is classified failed");
  const auto failed = LastRun(*ctrl, "failed");
  EmitRun("failed", failed);
  Check(failed.code == "AGENT.WORKER_FAILED", "FCMA reports AGENT.WORKER_FAILED: " + failed.code);
  Check(failed.worker_txn_order != 0 && !failed.worker_txn_committed, "the failed worker's transaction was rolled back, not left open");
  clock->AdvanceUs(1'000'001);
  Check(WaitFor([&] { return ctrl->Snapshot().restarts >= restarts_before + 1; }, 30000), "L5 restarted the failed agent (restart count + 1)");
  Check(WaitFor([&] { return PageZeroTotal(s.path) == total_now + inc; }, 60000), "the restarted run grew the file by exactly one increment");
  // the restart budget: a worker that always fails exhausts it and the circuit opens
  // NEW (restart/enrollment follow-up): the manual clock moves ONLY while the controller is idle (no FCMA or PAMA run in flight, the previous run reaped, its
  // restart pending or the circuit open). Its run deadline (policy max_runtime_us, 60 s) and the restart window (600 s) are measured on that clock, so a 70 s
  // step taken while a restarted run is still starting is a DEADLINE CANCEL of that run: it fails (and counts against the budget) WITHOUT reaching before_grow,
  // and the hook count below then reads 3 for 4 runs. The step now follows the evidence that the run before it ended, never wall time.
  // OLD: after the first grow_now the loop advanced the clock by 70 s every 50 ms of wall time whenever fcma_started == fcma_ended (also true while a restart had
  // been taken but not yet counted as started, and before the first command was taken at all), and the part above waited only for the file to grow, not for the
  // run that grew it to be reaped.
  Check(WaitFor([&] { return CountRuns(*ctrl, "grown") >= 1; }, 60000), "the restarted run is reaped (it succeeded: the failure history of the window is cleared)");
  const auto Idle = [&] {
    const auto n = ctrl->Snapshot();
    return n.fcma_started == n.fcma_ended && n.pama_started == n.pama_ended;
  };
  Check(WaitFor(Idle, 60000), "no FCMA or PAMA run is in flight before the manual clock moves");
  auto always = std::make_shared<std::atomic<int>>(0);
  srv::SetNativeAgentPhaseHookForTest([always](const char* p) {
    if (std::strcmp(p, "before_grow") == 0) {
      always->fetch_add(1);
      throw std::runtime_error("injected persistent failure");
    }
  });
  const u64 exhausted_before = ctrl->Snapshot().restart_budget_exhausted;
  const u64 ended_base = ctrl->Snapshot().fcma_ended;
  clock->AdvanceUs(61'000'000);  // past the success cooldown, with nothing running
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
  for (int attempt = 1; attempt <= 12; ++attempt) {
    // the attempt-th run reaches the failing hook, then is reaped (failure noted, back-off set or circuit opened) in one critical section of the controller
    Check(WaitFor([&] { return always->load() >= attempt; }, 60000), "persistent failure attempt " + Num(static_cast<u64>(attempt)) + " reached the worker");
    Check(WaitFor([&] { return ctrl->Snapshot().fcma_ended >= ended_base + static_cast<u64>(attempt); }, 60000),
          "persistent failure attempt " + Num(static_cast<u64>(attempt)) + " was reaped");
    if (ctrl->Snapshot().restart_budget_exhausted != exhausted_before) break;
    Check(WaitFor(Idle, 60000), "idle before the clock moves past the back-off");
    clock->AdvanceUs(70'000'000);  // beyond the largest back-off (60 s): the retry is due, and no run is in flight to be cancelled by the step
  }
  Check(WaitFor([&] { return ctrl->Snapshot().restart_budget_exhausted > exhausted_before; }, 30000), "the restart budget was exhausted and the circuit opened (no endless restart)");
  Line("budget", "failures_seen=" + Num(static_cast<u64>(always->load())) + " restarts=" + Num(ctrl->Snapshot().restarts));
  Check(always->load() == 4, "the persistent failure was attempted a bounded number of times (budget 3 + the first run): " + Num(static_cast<u64>(always->load())));
  ctrl->Stop();
  Check(WaitFor(AgentThreadsGone, 3000), "no agent thread is left");
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
int Uncertain(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages();
  const u64 inc = srv::NativeGrowthPolicyTable{}.IncrementPages(P);
  auto fired = std::make_shared<std::atomic<bool>>(false);
  InstallScript({std::chrono::milliseconds(0), 0, true}, std::make_shared<std::atomic<int>>(0), fired);
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] { return ctrl->Snapshot().fcma_ended >= 1; }, 60000), "the first growth run ends");
  const auto first = LastRun(*ctrl, "refused");
  EmitRun("uncertain", first);
  Check(fired->load(), "the page-zero commit's sync was failed once (the write reached the file)");
  Check(first.grow.uncertain_effect && first.quarantined_after && ctrl->Snapshot().quarantined,
        "the uncertain commit quarantined the allocation index: uncertain=" + Num(first.grow.uncertain_effect));
  Check(kit->index->total_pages() == total0 && PageZeroTotal(s.path) == total0 + inc,
        "the index still says the old total while the file says the new one (the stale state the quarantine protects)");
  // OLD (until audit P3): the uncertain run's transaction was rolled back (the growth's effect stands). NEW: the run's request transaction A committed (the growth ran
  // because it did) and transaction B COMMITTED the growth_quarantined outcome entry: the quarantine IS the evidence of the uncertain effect (a refused or uncertain
  // run's outcome is evidence, so it commits). The effect still stands; the check that the transactions are not left open is kept (both ended, the session ended).
  Check(first.worker_txn_order != 0 && first.worker_txn_a_committed && first.worker_txn_committed && first.worker_session_ended && first.evidence_outcome_ordinal != 0,
        "the uncertain run's transactions both committed: the request and the growth_quarantined outcome (the growth's effect stands)");
  // the next attempt re-derives the index (Reset+Build as one step) before it grows, from the file
  InstallScript({});
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
  Check(WaitFor([&] { return CountRuns(*ctrl, "grown") >= 1; }, 60000), "the next attempt grows");
  const auto grown = LastRun(*ctrl, "grown");
  EmitRun("after_rebuild", grown);
  Check(grown.reconciled_index && ctrl->Snapshot().index_rebuilds >= 1 && !ctrl->Snapshot().quarantined, "the worker re-derived the index (Reset+Build) before growing and cleared the quarantine");
  Check(grown.grow.old_total_pages == total0 + inc && grown.grow.new_total_pages == total0 + 2 * inc, "growth from the reconciled total: never doubled, never lost");
  const auto oracle = Oracle(s.path, total0 + 2 * inc, P);
  Check(oracle.ok() && oracle.free_live == kit->index->free_count(), "the index's free count equals the file's (index == scan): index=" + Num(kit->index->free_count()) +
                                                                          " scan=" + Num(oracle.free_live) + " " + oracle.error);
  ctrl->Stop();
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
int Refusals(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages();
  const u64 file0 = FileBytes(s.path);
  const auto run_refusal = [&](const std::string& name, srv::NativeGrowthPolicyTable policy, bool via_post, const std::string& expect_code) {
    auto o = BaseOptions(s.path);
    o.policy = policy;
    auto ctrl = StartController(s, o);
    if (!ctrl) return;
    if (via_post) {
      pg::GrowthMailRequest r;
      r.filespace_uuid = kit->filespace_uuid;
      r.lane = pg::GrowthLane::urgent;
      r.reason = pg::GrowthReason::allocation_refused;
      r.free_pages = 0;
      kit->index->SetReservePages(kit->index->free_count() + 1);  // an allocation at the reserve really is an emergency
      kit->mailbox->Post(r);
    } else {
      ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
    }
    Check(WaitFor([&] { return CountRuns(*ctrl, "refused") >= 1; }, 30000), name + ": the run is refused");
    const auto run = LastRun(*ctrl, "refused");
    EmitRun(name, run);
    Check(run.code == expect_code, name + ": the specific code " + expect_code + " (got " + run.code + ")");
    Check(PageZeroTotal(s.path) == total0 && FileBytes(s.path) == file0, name + ": the file is unchanged by the refusal");
    ctrl->Stop();
    kit->index->SetReservePages(0);
    pg::GrowthMailRequest drop;
    while (kit->mailbox->TryTake(drop)) {}
  };
  srv::NativeGrowthPolicyTable guard;
  guard.host_free_space_reserve_bytes = 1ull << 50;  // never satisfiable: the host free-space guard
  run_refusal("host_guard", guard, false, "STORAGE.GROWTH.HOST_SPACE_GUARD");
  srv::NativeGrowthPolicyTable maximum;
  maximum.max_total_bytes = total0 * P;  // already at the policy maximum
  run_refusal("at_maximum", maximum, false, "STORAGE.GROWTH.AT_MAXIMUM");
  srv::NativeGrowthPolicyTable disabled;
  disabled.growth_enabled = false;
  run_refusal("growth_disabled", disabled, true, "FILESPACE_AGENT.ACTION_RECOMMEND_ONLY");
  srv::NativeGrowthPolicyTable per_action;
  per_action.max_bytes_per_action = P;  // one page: the increment is more than one action may add
  run_refusal("action_too_large", per_action, false, "STORAGE.GROWTH.ACTION_TOO_LARGE");
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
// decision 9: the serving open's report carries the unaccounted-tail vector (printed for every scenario as OPENREPORT); the next growth DISCARDS the tail.
int Tail(Served& s) {
  const auto& db = s.started.state.databases.front();
  const std::uint32_t P = g_page_size;
  Check(db.native_extent_observed && db.native_unaccounted_tail && db.native_unaccounted_tail_code == "STORAGE.GROWTH.UNACCOUNTED_TAIL",
        "the serving open reports the unaccounted tail as a message vector (code and values)");
  Check(db.native_unaccounted_pages == 2 && db.native_unaccounted_partial_bytes == 17 && db.native_unaccounted_bytes == 2ull * P + 17 &&
            db.native_observed_bytes == db.native_declared_bytes + 2ull * P + 17,
        "the tail vector's values: two whole pages and 17 bytes");
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] { return CountRuns(*ctrl, "grown") >= 1; }, 60000), "the growth runs over a file with a ragged tail");
  const auto grown = LastRun(*ctrl, "grown");
  EmitRun("tail_growth", grown);
  Check(grown.grow.tail_bytes_discarded == 2ull * P + 17, "the growth discarded exactly the unaccounted tail: " + Num(grown.grow.tail_bytes_discarded));
  Check(FileBytes(s.path) == grown.grow.new_total_pages * P, "after the growth the file is exactly the new total long (no tail left)");
  ctrl->Stop();
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
int Coordinator(Served& s) {
  // the PRODUCTION start: the server's agent runtime (StartCoordinator) starts the native frame for a natively opened database
  srv::ServerAgentRuntime runtime;
  std::vector<srv::ServerDiagnostic> diagnostics;
  Check(runtime.StartCoordinator(s.config, s.started.state, &diagnostics, nullptr), "the coordinator starts the native frame");
  Check(WaitFor([&] { return ThreadNames().find("sb-l5") != std::string::npos; }, 5000), "the L5 thread sb-l5 exists after StartCoordinator: " + ThreadNames());
  const auto kit = s.loop->BuildGrowthKit();
  Check(kit != nullptr, "kit");
  if (!kit) return 1;
  const u64 total0 = kit->index->total_pages();
  const std::uint32_t P = kit->page_size_bytes;
  const u64 lw = kit->index->low_water_pages();
  Check(WaitFor([&] { return kit->index->low_water_pages() != 0; }, 20000), "PAMA installed the allocation envelope (low-water mark)");
  UserWriter user;
  Check(user.Open(kit, s.path), "user writer");
  u64 n = 0;
  while (kit->index->free_count() > kit->index->low_water_pages() && n < total0 * 2) {
    if (!user.Alloc().ok()) break;
    ++n;
  }
  (void)user.Alloc();
  Check(WaitFor([&] { return PageZeroTotal(s.path) > total0; }, 60000), "the production-started agents grew the file");
  Line("coordinator", "total0=" + Num(total0) + " total1=" + Num(PageZeroTotal(s.path)) + " increment=" + Num(srv::NativeGrowthPolicyTable{}.IncrementPages(P)) + " lw=" + Num(lw));
  Check(PageZeroTotal(s.path) == total0 + srv::NativeGrowthPolicyTable{}.IncrementPages(P), "the growth is the policy increment");
  const auto stopped = runtime.Stop();
  Check(stopped.ok(), "the runtime stops");
  Check(WaitFor(AgentThreadsGone, 3000), "Stop joined every agent thread: " + ThreadNames());
  return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------
int ShutdownInflight(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages();
  auto calls = std::make_shared<std::atomic<int>>(0);
  InstallScript({std::chrono::milliseconds(200), -1}, calls);  // every extension chunk sleeps: a long growth
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] { return calls->load() >= 2; }, 30000), "the growth is in flight (extension chunks are running)");
  const auto t0 = Clock::now();
  ctrl->Stop();  // cooperative: the cancel flag stops the grower at its next chunk
  const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
  Line("shutdown", "stop_ms=" + Num(static_cast<u64>(stop_ms)) + " chunks=" + Num(static_cast<u64>(calls->load())) + " page_zero_total=" + Num(PageZeroTotal(s.path)));
  Check(WaitFor(AgentThreadsGone, 3000), "no agent thread is left after a shutdown during a growth");
  Check(PageZeroTotal(s.path) == total0, "the in-flight growth was cancelled before page zero's write: the declared total is unchanged");
  const auto oracle = Oracle(s.path, total0, P);
  Check(oracle.ok(), "the file is valid after the cooperative stop: " + oracle.error);
  const u64 bytes = FileBytes(s.path);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  Check(FileBytes(s.path) == bytes, "no growth after the stop");
  return 0;
}

}  // namespace

// ==========================================================================================================================================
// EVIDENCE scenarios (audit P3/P4). The child only DRIVES the real agents and prints what the frame reported (PROOF lines); the driver proves the durable content
// from the file with the raw oracle in a new process.
std::string Rights(const srv::NativeAgentPrincipalFact& f) {
  return std::string("append=") + Num(f.right_evidence_append) + " lifecycle=" + Num(f.right_lifecycle_control) + " internal=" + Num(f.right_control_internal) +
         " approve=" + Num(f.right_action_approve);
}
void PrintAgents(const srv::NativeLoopGrowthKit& kit) {
  Line("agents_l5", "principal=" + Hex(kit.agents.l5.principal_uuid) + " type=" + Hex(kit.agents.l5.agent_type_uuid) + " " + Rights(kit.agents.l5));
  Line("agents_fcma", "principal=" + Hex(kit.agents.fcma.principal_uuid) + " type=" + Hex(kit.agents.fcma.agent_type_uuid) + " " + Rights(kit.agents.fcma));
  Line("agents_pama", "principal=" + Hex(kit.agents.pama.principal_uuid) + " type=" + Hex(kit.agents.pama.agent_type_uuid) + " " + Rights(kit.agents.pama));
  // NEW (P4a, SB_AGENT_WORKER_TYPE_BINDING): the L4 growth worker's own principal (binding row targeting the worker type's constant)
  Line("agents_growth_worker", "principal=" + Hex(kit.agents.growth_worker.principal_uuid) + " type=" + Hex(kit.agents.growth_worker.agent_type_uuid) + " " +
                                   Rights(kit.agents.growth_worker));
  Line("service", "principal=" + Hex(kit.service_principal_uuid));
}
void EmitEvidence(const std::string& tag, const srv::NativeGrowthRunRecord& r) {
  Line(tag, "outcome=" + r.outcome + " code=" + r.code + " cause=" + (r.evidence_cause.empty() ? std::string("-") : r.evidence_cause) + " request=" + Hex(r.request_uuid) +
                " req_ord=" + Num(r.evidence_requested_ordinal) + " seal_a=" + Num(r.evidence_seal_a_ordinal) + " out_ord=" + Num(r.evidence_outcome_ordinal) + " seal_b=" +
                Num(r.evidence_seal_b_ordinal) + " txn_a=" + Num(r.worker_txn_order) + " txn_a_uuid=" + Hex(r.worker_txn_uuid) + " txn_b=" + Num(r.worker_txn_b_order) +
                " txn_b_uuid=" + Hex(r.worker_txn_b_uuid) + " session=" + Hex(r.worker_session_uuid) + " a_committed=" + Num(r.worker_txn_a_committed) + " b_committed=" +
                Num(r.worker_txn_committed) + " gap=" + Num(r.evidence_gap) + " principal=" + Hex(r.principal_uuid) + " instance=" + Hex(r.worker_instance) + " filespace=" +
                Hex(r.filespace_uuid) + " attempted=" + Num(r.grow_attempted) + " old_total=" + Num(r.grow.old_total_pages) + " new_total=" + Num(r.grow.new_total_pages) +
                " pages=" + Num(r.grow.pages_added) + " maps=" + Num(r.grow.map_pages_added) + " reconciled=" + Num(r.reconciled_index));
}
// Fails the n-th ENTRY-LIKE write (512 bytes at an in-page offset >= 512: an audit entry slot) of the evidence sink without writing it; forwards everything else.
class EntryFailSink final : public dk::CarefulWriteSink {
 public:
  EntryFailSink(dk::CarefulWriteSink& inner, int fail_at, std::uint32_t page_size, std::shared_ptr<std::atomic<int>> seen)
      : inner_(inner), fail_at_(fail_at), page_size_(page_size), seen_(std::move(seen)) {}
  dk::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override {
    if (b.size() == 512 && (o % page_size_) >= 512 && seen_->fetch_add(1) + 1 == fail_at_) {
      dk::BoundedIoResult r;
      r.operation = dk::BoundedIoOperation::write;
      r.error = dk::BoundedIoError::native_failure;
      r.native_error = 5;
      return r;
    }
    return inner_.WriteAt(o, b);
  }
  dk::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override { return inner_.ReadAt(o, b); }
  dk::BoundedIoResult Sync() override { return inner_.Sync(); }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
  dk::CarefulExtendResult ExtendTo(u64 n, dk::CarefulExtendReservation r) noexcept override { return inner_.ExtendTo(n, r); }
  dk::CarefulSizeResult ObserveSize() noexcept override { return inner_.ObserveSize(); }
  dk::CarefulTruncateResult TruncateTo(u64 n) noexcept override { return inner_.TruncateTo(n); }

 private:
  dk::CarefulWriteSink& inner_;
  int fail_at_;
  std::uint32_t page_size_;
  std::shared_ptr<std::atomic<int>> seen_;
};
void InstallEvidenceFail(int fail_at, std::uint32_t page_size) {
  auto seen = std::make_shared<std::atomic<int>>(0);
  srv::SetNativeAgentEvidenceSinkWrapperForTest([=](dk::CarefulWriteSink& inner) -> std::unique_ptr<dk::CarefulWriteSink> {
    return std::make_unique<EntryFailSink>(inner, fail_at, page_size, seen);
  });
}
// A user-style append (the loop/user path): its own descriptor, NOT a management port, management=false (users yield nothing to agents).
pg::AuditAppendResult UserAppend(UserWriter& user, const srv::NativeLoopGrowthKit& kit, unsigned tag) {
  pg::AuditAppendRequest r;
  r.entry.kind = static_cast<std::uint16_t>(pg::AuditEntryKind::chain_checkpoint);
  r.entry.event_time_utc_us = static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  r.entry.payload[0] = 0xAB0000 + tag;
  r.management = false;
  return kit.audit_chain->Append(*user.sink, r);
}
u64 ChainEntries(const srv::NativeLoopGrowthKit& kit) { return kit.audit_chain ? kit.audit_chain->head().entries : 0; }

int EvOk(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  PrintAgents(*kit);
  Check(kit->audit_chain != nullptr, "the kit carries the audit chain");
  Check(!kit->agents.l5.principal_uuid.is_nil() && !kit->agents.fcma.principal_uuid.is_nil() && !kit->agents.pama.principal_uuid.is_nil(),
        "L5, FCMA and PAMA each have a principal found by UUID");
  Check(kit->agents.l5.principal_uuid == kit->service_principal_uuid, "L5's principal is the service principal of the runtime binding");
  Check(kit->agents.fcma.principal_uuid != kit->agents.l5.principal_uuid && kit->agents.pama.principal_uuid != kit->agents.fcma.principal_uuid,
        "the three types hold three DIFFERENT principals");
  // NEW (P4a): the growth worker has its own principal, found by UUID, distinct from the three, with the growth rights through its task-group role.
  Check(!kit->agents.growth_worker.principal_uuid.is_nil() && kit->agents.growth_worker.principal_uuid != kit->agents.fcma.principal_uuid &&
            kit->agents.growth_worker.principal_uuid != kit->agents.l5.principal_uuid && kit->agents.growth_worker.principal_uuid != kit->agents.pama.principal_uuid,
        "the L4 growth worker has its OWN principal found by UUID (P4a)");
  Check(kit->agents.growth_worker.right_lifecycle_control && kit->agents.growth_worker.right_control_internal && kit->agents.growth_worker.right_evidence_append,
        "the growth worker's projected rights include lifecycle control, control-internal and evidence append (role ...0604)");
  const u64 entries0 = ChainEntries(*kit);
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] { return CountRuns(*ctrl, "grown") >= 1; }, 60000), "the growth runs");
  const auto run = LastRun(*ctrl, "grown");
  EmitEvidence("evrun", run);
  Line("chain", "entries_before=" + Num(entries0) + " entries_after=" + Num(ChainEntries(*kit)));
  Check(run.worker_txn_a_committed && run.worker_txn_committed && run.evidence_requested_ordinal != 0 && run.evidence_seal_a_ordinal > run.evidence_requested_ordinal &&
            run.evidence_outcome_ordinal > run.evidence_seal_a_ordinal && run.evidence_seal_b_ordinal > run.evidence_outcome_ordinal,
        "the run record shows requested < seal A < outcome < seal B, both transactions committed");
  Check(ChainEntries(*kit) == entries0 + 4, "exactly four entries were appended for the run");
  ctrl->Stop();
  return 0;
}

int EvRefused(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  PrintAgents(*kit);
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages();
  const auto run_refusal = [&](const std::string& name, srv::NativeGrowthPolicyTable policy, bool via_post, const std::string& expect_code) {
    auto o = BaseOptions(s.path);
    o.policy = policy;
    auto ctrl = StartController(s, o);
    if (!ctrl) return;
    const u64 before = ChainEntries(*kit);
    if (via_post) {
      pg::GrowthMailRequest r;
      r.filespace_uuid = kit->filespace_uuid;
      r.lane = pg::GrowthLane::urgent;
      r.reason = pg::GrowthReason::allocation_refused;
      r.free_pages = 0;
      kit->index->SetReservePages(kit->index->free_count() + 1);
      kit->mailbox->Post(r);
    } else {
      ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
    }
    Check(WaitFor([&] { return CountRuns(*ctrl, "refused") >= 1; }, 30000), name + ": the run is refused");
    const auto run = LastRun(*ctrl, "refused");
    EmitEvidence("evrefusal_" + name, run);
    Line("evrefusal_chain_" + name, "entries_before=" + Num(before) + " entries_after=" + Num(ChainEntries(*kit)));
    Check(run.code == expect_code, name + ": the specific code " + expect_code + " (got " + run.code + ")");
    Check(PageZeroTotal(s.path) == total0, name + ": page zero's total is unchanged");
    ctrl->Stop();
    kit->index->SetReservePages(0);
    pg::GrowthMailRequest drop;
    while (kit->mailbox->TryTake(drop)) {}
  };
  srv::NativeGrowthPolicyTable guard;
  guard.host_free_space_reserve_bytes = 1ull << 50;
  run_refusal("host_guard", guard, false, "STORAGE.GROWTH.HOST_SPACE_GUARD");
  srv::NativeGrowthPolicyTable maximum;
  maximum.max_total_bytes = total0 * P;
  run_refusal("at_maximum", maximum, false, "STORAGE.GROWTH.AT_MAXIMUM");
  srv::NativeGrowthPolicyTable disabled;
  disabled.growth_enabled = false;
  run_refusal("growth_disabled", disabled, true, "FILESPACE_AGENT.ACTION_RECOMMEND_ONLY");
  srv::NativeGrowthPolicyTable per_action;
  per_action.max_bytes_per_action = P;
  run_refusal("action_too_large", per_action, false, "STORAGE.GROWTH.ACTION_TOO_LARGE");
  return 0;
}

// fail_at: 1 = the growth_requested append, 2 = the seal of transaction A, 3 = the OUTCOME append (after the effect)
int EvFail(Served& s, int fail_at) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages(), inc = srv::NativeGrowthPolicyTable{}.IncrementPages(P);
  InstallEvidenceFail(fail_at, P);
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  const u64 before = ChainEntries(*kit);
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] { return ctrl->Snapshot().fcma_ended >= 1; }, 60000), "the run ends");
  const auto snap = ctrl->Snapshot();
  srv::NativeGrowthRunRecord run;
  for (const auto& r : snap.runs)
    if (r.trigger != "page_manager_reconcile") run = r;
  EmitEvidence("evfail", run);
  Line("evfail_state", "entries_before=" + Num(before) + " entries_after=" + Num(ChainEntries(*kit)) + " page_zero_total=" + Num(PageZeroTotal(s.path)) + " total0=" + Num(total0) +
                           " inc=" + Num(inc) + " gaps=" + Num(snap.evidence_gaps) + " degraded=" + Num(snap.degraded) + " last_cause=" + snap.last_evidence_cause +
                           " chain_failed=" + Num(kit->audit_chain->failed()));
  if (fail_at < 3) {
    Check(!run.grow_attempted && run.code == "AGENT.EVIDENCE.REQUESTED_NOT_COMMITTED" && PageZeroTotal(s.path) == total0,
          "the growth did NOT run when the requested evidence could not be committed: code=" + run.code);
    Check(!run.worker_txn_a_committed, "transaction A was not committed");
  } else {
    Check(run.grow_attempted && run.grow.committed && PageZeroTotal(s.path) == total0 + inc, "the growth ran and its effect STANDS");
    Check(run.code == "AGENT.EVIDENCE.AFTER_EFFECT_FAILED" && run.evidence_gap && snap.degraded && snap.evidence_gaps == 1,
          "an evidence gap: typed code, the run flagged, the agent degraded, one gap counted");
    Check(!run.worker_txn_committed, "transaction B was rolled back");
  }
  // FAIL-CLOSED: the chain latched failed; a later run with the fault removed is refused too (until reopen)
  srv::SetNativeAgentEvidenceSinkWrapperForTest({});
  Check(kit->audit_chain->failed(), "the chain latched failed after the write failure");
  const u64 total1 = PageZeroTotal(s.path);
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
  Check(WaitFor([&] { return ctrl->Snapshot().fcma_ended >= 2; }, 60000), "the second run ends");
  srv::NativeGrowthRunRecord second;
  for (const auto& r : ctrl->Snapshot().runs)
    if (r.trigger != "page_manager_reconcile") second = r;
  EmitEvidence("evfail_second", second);
  Check(second.code == "AGENT.EVIDENCE.REQUESTED_NOT_COMMITTED" && second.evidence_cause == "AUDIT.CHAIN.FAILED_CLOSED" && !second.grow_attempted && PageZeroTotal(s.path) == total1,
        "fail-closed: a chain that cannot append refuses the growth, cause AUDIT.CHAIN.FAILED_CLOSED: code=" + second.code + " cause=" + second.evidence_cause);
  ctrl->Stop();
  return 0;
}

int EvNoAction(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  const u64 before = ChainEntries(*kit);
  const auto snap0 = ctrl->Snapshot();
  pg::GrowthMailRequest r;
  r.filespace_uuid = kit->filespace_uuid;
  r.lane = pg::GrowthLane::normal;
  r.reason = pg::GrowthReason::low_water;
  r.free_pages = kit->index->free_count();
  kit->mailbox->Post(r);  // plenty of free pages: FCMA decides nothing
  Check(WaitFor([&] { return ctrl->Snapshot().fcma_ended >= 1; }, 30000), "FCMA's run ends");
  ctrl->PostCommand({srv::NativeAgentCommandKind::reconcile_page_manager, 0, false, {}});
  Check(WaitFor([&] { return ctrl->Snapshot().pama_ended >= snap0.pama_ended + 1; }, 30000), "PAMA's reconciliation ends");
  const auto run = LastRun(*ctrl, "no_action");
  EmitEvidence("evnoaction", run);
  Line("evnoaction_chain", "entries_before=" + Num(before) + " entries_after=" + Num(ChainEntries(*kit)) + " fcma_runs=" + Num(ctrl->Snapshot().fcma_ended));
  Check(run.outcome == "no_action" && run.worker_txn_order == 0 && ChainEntries(*kit) == before, "a no-action run writes nothing: no session, no transaction, no entry");
  ctrl->Stop();
  return 0;
}

int EvCrash(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  srv::SetNativeAgentPhaseHookForTest([](const char* p) {
    if (std::strcmp(p, "after_request_commit") != 0) return;
    std::printf("PROOF crash_point transaction A committed, killing the process before the growth\n");
    std::fflush(stdout);
    ::raise(SIGKILL);
  });
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  std::this_thread::sleep_for(std::chrono::seconds(60));  // the hook kills the process long before this
  Check(false, "the crash hook did not fire");
  return 1;
}

// A nearly full file: user allocations are refused at the reserve; the chain is filled to one slot before its boundary; the growth's evidence must cross the page boundary
// FROM THE RESERVE (system-owned) and be durable.
int EvFull(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  const std::uint32_t P = kit->page_size_bytes;
  const u64 total0 = kit->index->total_pages();
  // The agents start AFTER the file is full (their envelope would otherwise grow the file as the allocations cross the low-water mark).
  UserWriter user;
  Check(user.Open(kit, s.path), "user writer");
  std::string refusal;
  u64 allocated = 0;
  for (; allocated < total0 * 2; ++allocated) {
    const auto r = user.Alloc();
    if (!r.ok()) {
      refusal = pg::AllocationWriteErrorName(r.error);
      break;
    }
  }
  Check(refusal == "reserve_reached", "user allocations are refused at the reserve (the file is nearly full): " + refusal);
  const u64 total_now = kit->index->total_pages();
  // fill the chain to ONE slot before its boundary (user-style appends)
  const auto slots = kit->audit_chain->slots_per_page();
  unsigned filler = 0;
  while (kit->audit_chain->head().tail_used + 1 < slots && filler < 100000) {
    if (!UserAppend(user, *kit, filler).ok()) break;
    ++filler;
  }
  const auto head0 = kit->audit_chain->head();
  const u64 free0 = kit->index->free_count();
  Line("full_before", "total=" + Num(total_now) + " free=" + Num(free0) + " reserve=" + Num(kit->index->reserve_pages()) + " chain_pages=" + Num(head0.pages) + " tail_used=" + Num(head0.tail_used) +
                          " slots=" + Num(slots) + " entries=" + Num(head0.entries) + " fillers=" + Num(filler));
  Check(kit->audit_chain->head().tail_used + 1 == slots, "the chain's tail has one free slot left");
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
  Check(WaitFor([&] { return CountRuns(*ctrl, "grown") >= 1; }, 60000), "the growth runs and completes on the nearly full file");
  // THE FIRST growth run (the file is nearly full, so the reserve use itself starts an automatic emergency run, possibly before the command: whichever ran first is the
  // run under test; later runs add more entries, which the assertions allow)
  srv::NativeGrowthRunRecord run;
  for (const auto& r : ctrl->Snapshot().runs)
    if (r.outcome == "grown" && r.trigger != "page_manager_reconcile") {
      run = r;
      break;
    }
  Check(run.outcome == "grown", "the first growth run grew the file");
  EmitEvidence("evfull", run);
  const auto head1 = kit->audit_chain->head();
  Line("full_after", "chain_pages=" + Num(head1.pages) + " entries=" + Num(head1.entries) + " tail_used=" + Num(head1.tail_used) + " total=" + Num(kit->index->total_pages()));
  Check(head1.pages >= head0.pages + 1, "the chain crossed a page boundary while the file was full: the page came from the reserve");
  Check(head1.entries >= head0.entries + 4 && run.evidence_requested_ordinal >= head0.entries && run.evidence_seal_b_ordinal == run.evidence_requested_ordinal + 3,
        "all four evidence entries of the first growth run are in the chain, consecutive, after the filler entries");
  (void)P;
  ctrl->Stop();
  return 0;
}

// The deadline/shutdown cancel before page zero: {requested, seal, refused(cancelled), seal}.
int EvCancel(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  auto gate = HoldAt("before_grow");
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  const u64 total0 = kit->index->total_pages();
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] { return Entered(gate); }, 30000), "the worker is held at before_grow (transaction A committed)");
  std::thread stopper([&] { ctrl->Stop(); });  // sets the cooperative cancel flags, then joins
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  Open(gate);
  stopper.join();
  srv::NativeGrowthRunRecord run;
  for (const auto& r : ctrl->Snapshot().runs)
    if (r.trigger != "page_manager_reconcile") run = r;
  EmitEvidence("evcancel", run);
  Check(run.outcome == "cancelled" && PageZeroTotal(s.path) == total0, "the cancel before page zero grew nothing: outcome=" + run.outcome);
  return 0;
}

// A user-style append races a growth: the worker is held between the growth and its outcome; the user path appends meanwhile.
int EvUserRace(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  auto gate = HoldAt("before_outcome");
  auto ctrl = StartController(s, BaseOptions(s.path));
  if (!ctrl) return 1;
  UserWriter user;
  Check(user.Open(kit, s.path), "user writer");
  ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, false, {}});
  Check(WaitFor([&] { return Entered(gate); }, 60000), "the worker is held after the growth, before its outcome");
  std::vector<u64> ordinals;
  for (unsigned i = 0; i < 6; ++i) {
    const auto r = UserAppend(user, *kit, i);
    Check(r.ok(), "the user-path append succeeds while the worker holds a transaction open");
    ordinals.push_back(r.ordinal);
  }
  Open(gate);
  Check(WaitFor([&] { return CountRuns(*ctrl, "grown") >= 1; }, 60000), "the growth run completes");
  EmitEvidence("evrace", LastRun(*ctrl, "grown"));
  std::string list;
  for (auto o : ordinals) list += (list.empty() ? "" : ",") + Num(o);
  Line("evrace_user", "ordinals=" + list);
  ctrl->Stop();
  return 0;
}

// P-tests: the principals and rights the open found (measured against the raw rows by the driver).
int EvPrincipals(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  PrintAgents(*kit);
  return 0;
}

// P3: the frame's own decisions for a principal that lacks a right. The facts are the production ones with ONE adjustment (the seam), per variant.
//   1 no evidence-append right: nothing can be written: AGENT.EVIDENCE.APPEND_DENIED, the chain and the file unchanged
//   2 no lifecycle control, 3 no control-internal, 4 approve only (neither): AGENT.AUTHORIZATION_DENIED + refusal evidence (growth_refused, agent code authorization_denied)
//   5 principal not found by UUID: AGENT.PRINCIPAL_NOT_PROVISIONED, nothing written
int EvRights(Served& s) {
  const auto kit = s.loop->BuildGrowthKit();
  if (!kit) return 1;
  PrintAgents(*kit);
  const u64 total0 = PageZeroTotal(s.path);
  const auto run_variant = [&](int variant, const std::string& expect_code, u64 expect_added) {
    srv::SetNativeAgentPrincipalFactsAdjustForTest([variant](srv::NativeLoopAgentPrincipals& a) {
      // OLD: a.fcma.* (the worker acted under FCMA's principal). NEW (P4a): the worker's own fact decides.
      if (variant == 1) a.growth_worker.right_evidence_append = false;
      if (variant == 2) a.growth_worker.right_lifecycle_control = false;
      if (variant == 3) a.growth_worker.right_control_internal = false;
      if (variant == 4) {
        a.growth_worker.right_lifecycle_control = false;
        a.growth_worker.right_control_internal = false;
        a.growth_worker.right_action_approve = true;
      }
      if (variant == 5) a.growth_worker.principal_uuid = {};
    });
    auto ctrl = StartController(s, BaseOptions(s.path));
    if (!ctrl) return;
    const u64 before = ChainEntries(*kit);
    ctrl->PostCommand({srv::NativeAgentCommandKind::grow_now, 0, true, {}});
    Check(WaitFor([&] { return ctrl->Snapshot().fcma_ended >= 1; }, 60000), "variant " + Num(static_cast<u64>(variant)) + ": the run ends");
    srv::NativeGrowthRunRecord run;
    for (const auto& r : ctrl->Snapshot().runs)
      if (r.trigger != "page_manager_reconcile") run = r;
    EmitEvidence("evrights_" + Num(static_cast<u64>(variant)), run);
    Line("evrights_chain_" + Num(static_cast<u64>(variant)), "entries_before=" + Num(before) + " entries_after=" + Num(ChainEntries(*kit)));
    Check(run.code == expect_code && !run.grow_attempted && PageZeroTotal(s.path) == total0, "variant " + Num(static_cast<u64>(variant)) + ": code " + expect_code + ", the growth did not run: " + run.code);
    Check(ChainEntries(*kit) == before + expect_added, "variant " + Num(static_cast<u64>(variant)) + ": entries written " + Num(ChainEntries(*kit) - before) + ", expected " + Num(expect_added));
    ctrl->Stop();
  };
  run_variant(1, "AGENT.EVIDENCE.APPEND_DENIED", 0);
  run_variant(2, "AGENT.AUTHORIZATION_DENIED", 2);
  run_variant(3, "AGENT.AUTHORIZATION_DENIED", 2);
  run_variant(4, "AGENT.AUTHORIZATION_DENIED", 2);
  run_variant(5, "AGENT.PRINCIPAL_NOT_PROVISIONED", 0);
  srv::SetNativeAgentPrincipalFactsAdjustForTest({});
  return 0;
}

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const std::string scenario = argv[1];
  Served served;
  if (!Serve(served, argv[2])) {
    std::printf("CHILD_RESULT failures=1 reason=serve\n");
    return 1;
  }
  {
    const auto& db = served.started.state.databases.front();
    Line("openreport", "extent_observed=" + Num(db.native_extent_observed) + " unaccounted_tail=" + Num(db.native_unaccounted_tail) + " code=" + db.native_unaccounted_tail_code +
                           " declared_bytes=" + Num(db.native_declared_bytes) + " observed_bytes=" + Num(db.native_observed_bytes) + " unaccounted_bytes=" +
                           Num(db.native_unaccounted_bytes) + " unaccounted_pages=" + Num(db.native_unaccounted_pages) + " partial_bytes=" +
                           Num(db.native_unaccounted_partial_bytes));
  }
  int rc = 0;
  if (scenario == "lowwater") rc = Lowwater(served, false);
  else if (scenario == "lowwater_slow") rc = Lowwater(served, true);
  else if (scenario == "urgent_refused") rc = UrgentRefused(served);
  else if (scenario == "cooldown") rc = Cooldown(served);
  else if (scenario == "timer") rc = Timer(served);
  else if (scenario == "lifecycle") rc = Lifecycle(served);
  else if (scenario == "notdraining") rc = NotDraining(served);
  else if (scenario == "restart_failed") rc = RestartFailed(served);
  else if (scenario == "uncertain") rc = Uncertain(served);
  else if (scenario == "refusals") rc = Refusals(served);
  else if (scenario == "coordinator") rc = Coordinator(served);
  else if (scenario == "tail") rc = Tail(served);
  else if (scenario == "shutdown_inflight") rc = ShutdownInflight(served);
  else if (scenario == "ev_ok") rc = EvOk(served);
  else if (scenario == "ev_refused") rc = EvRefused(served);
  else if (scenario == "ev_fail_request") rc = EvFail(served, 1);
  else if (scenario == "ev_fail_seal") rc = EvFail(served, 2);
  else if (scenario == "ev_after_effect") rc = EvFail(served, 3);
  else if (scenario == "ev_noaction") rc = EvNoAction(served);
  else if (scenario == "ev_crash") rc = EvCrash(served);
  else if (scenario == "ev_full") rc = EvFull(served);
  else if (scenario == "ev_cancel") rc = EvCancel(served);
  else if (scenario == "ev_user_race") rc = EvUserRace(served);
  else if (scenario == "ev_principals") rc = EvPrincipals(served);
  else if (scenario == "ev_rights") rc = EvRights(served);
  else rc = 2;
  std::printf("CHILD_RESULT failures=%d rc=%d\n", failures, rc);
  std::fflush(stdout);
  return failures == 0 && rc == 0 ? 0 : 1;
}
