// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0
#pragma once

// SEARCH_KEY: SB_NATIVE_AGENT_FRAME (native growth S9/S10; owner 2026-12-01/04; plan: Claude-temp-directory/2027-01-25-growth-agents/plan.md).
//
// THE NATIVE AGENT FRAME: agents are internal robot THREADS of the SBsrv process (SB_CLARIFY_AGENTS_ARE_THREADS_NOT_CLIENTS), not clients. ONE L5 controlling agent
// (thread "sb-l5") is started by the server after the native open verified the database and stopped before the database loop closes; it spawns L3 agents BY POLICY
// (FCMA: filespace_capacity_manager, one per node; PAMA: page_allocation_manager, one per filespace), and each L3 spawns its OWN L4 workers (FCMA ->
// filespace_capacity_growth_worker). L5 never launches an L4. An agent STARTS, WORKS, COMMITS and ENDS (a timer or an event starts it again): there is no pause and
// no resume (SB_DRIFT_AGENT_PAUSE_RESUME). Cancellation is COOPERATIVE ONLY (AGENT-LIFECYCLE-COOPERATIVE-CANCELLATION-001): a flag the agent checks at its own
// boundaries; no thread is ever cancelled or killed. Management work never runs on a user's worker thread and never makes user work wait (threading principle,
// owner 2026-12-03): every agent thread runs at a lowered OS priority and talks to the database loop only through its queue (a refusal `busy` means "later").
//
// WHAT RUNS WHERE. The physical growth runs on the L4 worker's own thread through a ManagementPort on its OWN descriptor (never the loop's hosted writer). The
// agent's durable transactions (an internal session record + its transaction, committed at the end of the run) are REQUESTS to the loop, as every transaction is.
//
// DATA, NOT CODE: every number that decides an agent's behaviour is in ONE table (NativeGrowthPolicyTable below). The values are PROVISIONAL (owner: set by AI
// recommendations at the time of writing, intended to change); the S7 policy carrier will replace the table's source, not its shape.
//
// EVIDENCE (audit P3, owner 2026-12-05): a growth run's evidence of record is typed entries in the audit chain (SBAUDC01 pages), appended by the worker through its
// OWN ManagementPort with the chain write scope (never the loop's queue), in the design's TWO-TRANSACTION flow: transaction A writes `growth_requested` + a commit
// seal and commits-and-begins; the growth runs ONLY if that commit succeeded; transaction B writes the outcome entry + a seal and commits. A chain that cannot
// append refuses the growth (fail-closed); an outcome that cannot be written after an effect is a typed EVIDENCE GAP (degraded, reported, never silent, never
// faked). The run records below are DIAGNOSTIC process memory, NOT evidence of record (labelled as such); they stay for tests and SHOW-style snapshots.
//
// WHAT IS NOT HERE (stays RED with its cause, plan section 4): metric rows; a principal for the L4 growth worker (it has no UUID path, see
// NativeLoopAgentPrincipals); the engine API/SBLR growth command; the policy carrier; shadow growth.

#include "native_database_loop.hpp"
#include "native_loop_growth_kit.hpp"

#include "native_filespace_growth.hpp"
#include "native_filespace_add_run.hpp"
#include "engine/internal_api/native_filespace_management_api.hpp"
#include <future>
#include "management_port.hpp"
#include "uuid.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace scratchbird::server {

// ---- clock -----------------------------------------------------------------------------------------------------------------------------
// Monotonic microseconds. The L5 timer, cooldowns, back-off and deadlines all read this clock, so a test injects a manual one instead of sleeping.
class NativeAgentClock {
 public:
  virtual ~NativeAgentClock() = default;
  virtual std::int64_t NowUs() const noexcept = 0;
  virtual bool manual() const noexcept { return false; }
  // Manual clocks only: the controller registers its wake-up; Advance calls it.
  virtual void SetWake(std::function<void()> wake) { (void)wake; }
};
class RealAgentClock final : public NativeAgentClock {
 public:
  std::int64_t NowUs() const noexcept override {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
};
class ManualAgentClock final : public NativeAgentClock {
 public:
  explicit ManualAgentClock(std::int64_t start_us = 1'000'000'000) : now_(start_us) {}
  std::int64_t NowUs() const noexcept override { return now_.load(std::memory_order_acquire); }
  bool manual() const noexcept override { return true; }
  void SetWake(std::function<void()> wake) override {
    std::lock_guard lock(mutex_);
    wake_ = std::move(wake);
  }
  void AdvanceUs(std::int64_t us) {
    now_.fetch_add(us, std::memory_order_acq_rel);
    std::function<void()> wake;
    {
      std::lock_guard lock(mutex_);
      wake = wake_;
    }
    if (wake) wake();
  }

 private:
  std::atomic<std::int64_t> now_;
  std::mutex mutex_;
  std::function<void()> wake_;
};

// ---- the ONE provisional policy table --------------------------------------------------------------------------------------------------
// Every value is DATA (owner 2026-12-02/03/04): provisional AI defaults that WILL change. Byte-based values are converted to pages per filespace at use because
// each filespace has its own page size. The growth increment is the number of pages that gets as close to 10 MiB as possible without exceeding it
// (2560/1280/640/320/160/80 at 4K..128K).
struct NativeGrowthPolicyTable {
  std::uint64_t generation = 1;  // the policy version stamp carried in the sealed authorization receipt
  bool growth_enabled = true;
  std::uint64_t increment_bytes = 10ull * 1024 * 1024;
  double low_water_ratio = 0.50;                  // of target_free (spec value kept)
  std::uint32_t minimum_free_percent = 10;        // cap of the low-water mark by the filespace's own size (spec value kept)
  std::uint64_t reserve_min_pages = 4;            // system reserve = max(4 pages, 256 KiB): user allocations are refused at or below it
  std::uint64_t reserve_min_bytes = 256ull * 1024;
  std::uint64_t success_cooldown_us = 1'000'000;  // anti-thrash after a success; an emergency (free <= reserve) bypasses it
  std::uint64_t refusal_backoff_us = 60'000'000;  // after a refused growth (spec value 60 s)
  std::uint64_t check_interval_us = 900'000'000;  // the L5 timer (owner 2026-11-12: 15 minutes)
  std::uint64_t max_runtime_us = 60'000'000;      // deadline of one FCMA run; L5 cancels (cooperatively) after it
  std::uint64_t cancel_grace_us = 5'000'000;      // after the cancel flag, the grace before L5 marks the agent not draining
  std::uint64_t max_total_bytes = 0;              // 0 = no limit
  std::uint64_t max_bytes_per_action = 1ull << 30;
  std::uint64_t io_chunk_bytes = 1ull << 20;
  std::uint64_t max_maps_per_turn = 256;
  std::uint64_t host_free_space_reserve_bytes = 256ull << 20;
  bool require_native_reservation = true;
  std::uint64_t metric_max_age_us = 15'000'000;   // sb_page_free_count freshness (spec <= 15 s); older denies: FILESPACE_AGENT.METRIC_STALE
  // restart policy of a failed agent run (spec: retry budget + circuit breaker)
  std::uint32_t restart_budget = 3;
  std::uint64_t restart_backoff_us = 1'000'000, restart_backoff_max_us = 60'000'000, restart_window_us = 600'000'000;

  std::uint64_t IncrementPages(std::uint32_t page_size) const noexcept {
    return storage::page::GrowthIncrementPagesForBytes(page_size, increment_bytes);
  }
  std::uint64_t ReservePages(std::uint32_t page_size) const noexcept {
    const std::uint64_t by_bytes = page_size ? (reserve_min_bytes + page_size - 1) / page_size : 0;
    return by_bytes > reserve_min_pages ? by_bytes : reserve_min_pages;
  }
  // low water = min(ratio x target_free, minimum_free_percent x data-usable pages), never at or below the reserve (target_free = the increment, design
  // 4.3 #6/#7). SB_GROWTH_LOW_WATER_DATA_USABLE (owner ruling C1, 2026-12-16): the percentage is over the DATA-USABLE pages, total minus the static
  // resource-content extent (`static_pages`, which never becomes free). OLD: minimum_free_percent x total_pages (a fresh database with the stored
  // resource pack then sat below its own low water at some sizes and grew on first serve).
  std::uint64_t LowWaterPages(std::uint32_t page_size, std::uint64_t total_pages, std::uint64_t static_pages = 0) const noexcept {
    const std::uint64_t by_ratio = static_cast<std::uint64_t>(low_water_ratio * static_cast<double>(IncrementPages(page_size)));
    const std::uint64_t usable = static_pages < total_pages ? total_pages - static_pages : 0;
    const std::uint64_t by_percent = usable / 100 * minimum_free_percent + (usable % 100) * minimum_free_percent / 100;
    std::uint64_t lw = by_ratio < by_percent ? by_ratio : by_percent;
    const std::uint64_t reserve = ReservePages(page_size);
    return lw > reserve ? lw : reserve + 1;
  }
};

// ---- evidence ids (audit P3): the NUMERIC ids a growth-evidence entry carries (no code strings, no names in the file; the diagnostic registry UUIDs are P0) ---------
// Entry payload word 0 = trigger | lane << 8 | outcome << 16 | growth_error << 24 (16 bits) | agent_code << 40 (16 bits); the entry header's `outcome` u16 = the outcome id.
// Words 1..15: free_pages, total_pages, low_water, reserve, requested_pages, granted_pages, T0_total, T1_total, maps_appended, bytes, extend_us, maps_us, commit_us,
// started_us, ended_us (design 2.2; the *_us fields stay 0 where no timing exists).
namespace native_agent_evidence {
inline constexpr std::uint64_t kTriggerLowWater = 1, kTriggerAllocationRefused = 2, kTriggerReserveUsed = 3, kTriggerTimer = 4, kTriggerCommand = 5;
inline constexpr std::uint64_t kLaneNormal = 1, kLaneUrgent = 2;
inline constexpr std::uint16_t kOutcomeGrown = 1, kOutcomeRefused = 2, kOutcomeCancelled = 3, kOutcomeFailed = 4, kOutcomeQuarantined = 5;
// agent_code (the AGENT.* cause behind a refusal; 0 = none)
inline constexpr std::uint64_t kCodeNone = 0, kCodeRequestedNotCommitted = 1, kCodeAfterEffectFailed = 2, kCodePrincipalNotProvisioned = 3, kCodeAuthorizationDenied = 4,
                               kCodeAppendDenied = 5, kCodeOutcomeNotRecorded = 6, kCodeRecommendOnly = 7;
constexpr std::uint64_t Word0(std::uint64_t trigger, std::uint64_t lane, std::uint64_t outcome, std::uint64_t growth_error, std::uint64_t agent_code) noexcept {
  return trigger | (lane << 8) | (outcome << 16) | ((growth_error & 0xffff) << 24) | ((agent_code & 0xffff) << 40);
}
}  // namespace native_agent_evidence

// ---- agent identities and states --------------------------------------------------------------------------------------------------------
inline constexpr const char* kAgentTypeL5 = "agent_coordinator";
inline constexpr const char* kAgentTypeFcma = "filespace_capacity_manager";
inline constexpr const char* kAgentTypePama = "page_allocation_manager";
inline constexpr const char* kAgentTypeGrowthWorker = "filespace_capacity_growth_worker";

enum class NativeAgentState : std::uint8_t { created, starting, running, ended, failed };
const char* NativeAgentStateName(NativeAgentState state) noexcept;

// One agent THREAD: start, cooperative cancel, join. Owns its std::thread. No pause, no resume. The body receives the cancel flag.
class NativeAgentThread {
 public:
  using Body = std::function<void(const std::atomic<bool>& cancel)>;
  NativeAgentThread(std::string type_id, std::string thread_name) : type_id_(std::move(type_id)), thread_name_(std::move(thread_name)) {}
  NativeAgentThread(const NativeAgentThread&) = delete;
  NativeAgentThread& operator=(const NativeAgentThread&) = delete;
  ~NativeAgentThread();  // cancels and joins (never terminates a thread); a body that never returns blocks here (cooperative only)

  // Starts the thread; false when it was already started. `on_end` runs on the agent's thread as its LAST act (it must not block).
  bool Start(Body body, std::function<void()> on_end);
  void RequestCancel() noexcept { cancel_.store(true, std::memory_order_release); }
  bool cancel_requested() const noexcept { return cancel_.load(std::memory_order_acquire); }
  const std::atomic<bool>& cancel_flag() const noexcept { return cancel_; }
  NativeAgentState state() const noexcept { return state_.load(std::memory_order_acquire); }
  bool finished() const noexcept {
    const auto s = state();
    return s == NativeAgentState::ended || s == NativeAgentState::failed;
  }
  void Join();  // joins when joinable; cooperative: waits for the body to return
  std::thread::id thread_id() const noexcept;
  const std::string& type_id() const noexcept { return type_id_; }
  const std::string& failure() const noexcept { return failure_; }

 private:
  std::string type_id_, thread_name_;
  std::atomic<bool> cancel_{false};
  std::atomic<NativeAgentState> state_{NativeAgentState::created};
  std::thread thread_;
  mutable std::mutex id_mutex_;
  std::thread::id id_;
  std::string failure_;
};

// ---- the in-process message surface (S8 will add the engine API / SBLR entry that posts these) -------------------------------------------
// NEW (filespace catalog P4a, SB_FILESPACE_ADD_RUN): filespace_add = ADD FILESPACE, a task kind of the L4 growth worker ("growth by addition"). FCMA validates the
// command and launches the worker WITHOUT joining it (FCMA ends; L5 holds the running ADD worker and joins it when it ends, or at Stop). One ADD worker at a time;
// a second ADD command waits in L5's queue.
enum class NativeAgentCommandKind : std::uint8_t { grow_now, reconcile_page_manager, filespace_add };
struct NativeFilespaceAddTask {
  FilespaceAddAuthorization authorization;
  storage::database::FilespaceAddRequest request;
  std::promise<storage::database::FilespaceAddResult> done;  // fulfilled once, after the worker's commit (or its refusal)
};
struct NativeAgentCommand {
  NativeAgentCommandKind kind = NativeAgentCommandKind::grow_now;
  std::uint64_t pages = 0;        // 0 = the policy increment
  bool ignore_cooldown = false;   // a manual command may bypass the refusal back-off only with this flag (and, later, the right)
  core::platform::Uuid request_uuid;  // nil = the agent issues one
  std::shared_ptr<NativeFilespaceAddTask> add;  // filespace_add only
};

// ---- diagnostic run records (NOT evidence: process memory only; see the file comment) ----------------------------------------------------
struct NativeGrowthRunRecord {
  std::string trigger;     // low_water | allocation_refused | reserve_used | timer | command
  std::string lane;        // urgent | normal
  std::string outcome;     // no_action | grown | refused | cancelled | deferred | metric_stale | transaction_unavailable | failed
  std::string code;        // "" or the specific code (STORAGE.GROWTH.*, FILESPACE_AGENT.*, AGENT.*, ENGINE.NATIVE.*)
  core::platform::Uuid fcma_instance, worker_instance, request_uuid, filespace_uuid, principal_uuid;
  std::thread::id fcma_thread, worker_thread;
  std::int64_t started_us = 0, ended_us = 0;
  std::uint64_t free_pages_seen = 0, total_pages_seen = 0, low_water_pages = 0, reserve_pages = 0, requested_pages = 0;
  storage::page::GrowthOperationResult grow;  // the G8 fields (request/filespace, old/new totals, pages, bytes, maps, tail, chunks, syncs, committed, uncertain)
  bool grow_attempted = false;
  bool reconciled_index = false;  // the worker re-derived the allocation index (Reset+Build) before this attempt (decision 10)
  bool quarantined_after = false;
  // The durable transaction of the worker's run (internal session record + its transaction): the orders and UUIDs, as the loop reported them.
  std::uint64_t worker_txn_order = 0;
  core::platform::Uuid worker_txn_uuid, worker_session_uuid;
  bool worker_txn_committed = false, worker_session_ended = false;
  std::string transaction_code;  // a refusal of the transaction requests
  // The FCMA's read: a snapshot-point scope (no header, no number): the TIP's Next captured.
  std::uint64_t fcma_snapshot_next = 0;
  std::uint32_t cancel_observed = 0;
  // ---- evidence (audit P3): the chain ordinals the worker's appends got (0 = not written), as diagnostics. The chain is the evidence of record. ----
  std::uint64_t evidence_requested_ordinal = 0, evidence_seal_a_ordinal = 0, evidence_outcome_ordinal = 0, evidence_seal_b_ordinal = 0;
  core::platform::Uuid worker_txn_b_uuid;
  std::uint64_t worker_txn_b_order = 0;
  bool worker_txn_a_committed = false;  // the request transaction committed (the growth ran only because it did)
  std::string evidence_cause;           // the AUDIT.CHAIN.* / transaction cause behind an AGENT.EVIDENCE.* code
  bool evidence_gap = false;            // the outcome could not be written: requested without outcome (degraded)
};

struct NativeAgentEntrySnapshot {
  std::string type_id;
  core::platform::Uuid instance_uuid, parent_uuid;
  std::string state;  // created | running | ended | failed
  std::uint32_t starts = 0, restarts = 0;
  std::int64_t last_start_us = 0, last_end_us = 0, deadline_us = 0;
  std::string last_result;
  std::thread::id thread_id;
  bool abandoned = false;
};

struct NativeL5Snapshot {
  bool running = false;
  std::thread::id l5_thread;
  std::int64_t now_us = 0, next_timer_us = 0, success_cooldown_until_us = 0, refusal_until_us = 0, restart_backoff_until_us = 0;
  std::vector<NativeAgentEntrySnapshot> entries;  // L5 itself is entry 0
  std::vector<NativeGrowthRunRecord> runs;        // bounded ring (oldest dropped), newest last
  std::uint64_t posts_taken = 0, commands_taken = 0, timer_runs = 0, deferred_by_cooldown = 0, deferred_by_backoff = 0;
  std::uint64_t fcma_started = 0, fcma_ended = 0, worker_started = 0, worker_ended = 0, pama_started = 0, pama_ended = 0;
  std::uint64_t cancels_sent = 0, drain_timeouts = 0, restarts = 0, restart_budget_exhausted = 0;
  std::uint64_t add_started = 0, add_ended = 0;  // NEW (P4a): ADD FILESPACE worker runs
  bool add_running = false;
  // SB_NATIVE_WRITE_GATE (SU-1): L5's one gate pass after PAMA's first reconciliation: decided, whether the primary opened, and per filespace
  // "read_write" or the refusal code (AGENT.PAGE_MANAGER_STARTUP_NOT_GOOD when PAMA's first run was not good: no gate was opened).
  bool write_gate_decided = false, write_gate_primary_open = false;
  std::vector<std::pair<core::platform::Uuid, std::string>> write_gate_results;
  bool quarantined = false;       // an uncertain commit left the allocation index stale: the next growth attempt re-derives it first
  std::uint64_t index_rebuilds = 0;
  // EVIDENCE GAPS (audit P3): runs whose outcome entry could not be written after the request was durable. `degraded` stays true once a gap occurred (reported
  // until the next open: the chain's own verifier later reports REQUESTED_NO_OUTCOME for each).
  std::uint64_t evidence_gaps = 0;
  bool degraded = false;
  std::string last_evidence_cause;
  // The sb_page_free_count producer (PAMA's envelope): the last change.
  std::uint64_t free_pages = 0, total_pages = 0, low_water_pages = 0, reserve_pages = 0;
  std::int64_t metric_stamp_us = 0;
  std::uint64_t metric_changes = 0;
};

struct NativeL5Options {
  std::shared_ptr<NativeAgentClock> clock;  // null = the real clock
  NativeGrowthPolicyTable policy;
  std::string database_path;                // the database file (OpenServed's identity key, the host-space guard)
  bool timer_enabled = true;                // the 900 s T3 timer
  std::size_t run_record_capacity = 256;
};

#if defined(SB_NATIVE_AGENT_TEST_SEAMS)
// SB_TEST_SEAM (compiled ONLY into a test target that defines SB_NATIVE_AGENT_TEST_SEAMS and compiles native_growth_agents.cpp itself; sb_server_core has none of
// these symbols): wraps the sink every growth worker writes through (fault / slow injection); nothing set = the management port itself.
void SetNativeAgentSinkWrapperForTest(
    std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> wrapper);
// SB_TEST_SEAM: wraps the sink the agents' EVIDENCE appends (audit chain entries) write through, separately from the growth sink above (fault injection on the
// chain writes without shifting the growth's own write counts); nothing set = the management port itself.
void SetNativeAgentEvidenceSinkWrapperForTest(
    std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> wrapper);
// SB_TEST_SEAM: adjusts the principal/rights facts the frame decides on, at Controller::Start (a copy of the kit's: the production facts come from the file through the
// engine's authorization projection and are measured against the raw rows by proof_r2_principals_in_created_file). Lets a test drive the frame's own refusals for a
// principal that lacks a right (the file's pack gives role 604 every right the frame needs) without forging a database.
void SetNativeAgentPrincipalFactsAdjustForTest(std::function<void(NativeLoopAgentPrincipals&)> adjust);
// SB_TEST_SEAM: called on the L4 worker thread at named points ("worker_begin", "before_grow", "after_grow", and for evidence "after_request_commit",
// "before_outcome"); lets a test stall a growth.
void SetNativeAgentPhaseHookForTest(std::function<void(const char* phase)> hook);
#endif

class NativeL5Controller {
 public:
  // Starts the L5 thread (and, through it, PAMA's first reconciliation). `loop` is retained: the frame's threads use its queue and its kit's pointers, so the owner
  // MUST Stop() this controller before the loop closes (the frame holds the loop by shared_ptr so the object outlives its threads). Null + error text when the
  // database is not serving / has no allocation index.
  static std::unique_ptr<NativeL5Controller> Start(std::shared_ptr<NativeDatabaseLoop> loop, NativeL5Options options, std::string* error);
  // Public only so the factory can make_unique it: construct through Start (a default-constructed controller has no frame and every call on it is a no-op).
  NativeL5Controller() = default;
  NativeL5Controller(const NativeL5Controller&) = delete;
  NativeL5Controller& operator=(const NativeL5Controller&) = delete;
  ~NativeL5Controller();

  // Cooperative, ordered stop: no new starts, every child's cancel flag set, every thread joined (L4 workers first, then L3s, L5 last). Idempotent. Never
  // forces a thread: a body that does not return blocks the join (the close is then not clean; plan section 3).
  void Stop();

  // The in-process message entry (the engine API / SBLR surface is S8). Never blocks.
  void PostCommand(const NativeAgentCommand& command);
  // NEW (P4a, SB_FILESPACE_ADD_RUN): ADD FILESPACE through FCMA (the result is fulfilled after the worker's commit or refusal).
  std::future<storage::database::FilespaceAddResult> SubmitFilespaceAdd(const FilespaceAddAuthorization& authorization,
                                                                        const storage::database::FilespaceAddRequest& request);

  NativeL5Snapshot Snapshot() const;
  // SB_NATIVE_WRITE_GATE (SU-1): blocks until L5's one gate pass is over (after PAMA's first reconciliation), or L5 ended. The server's startup waits
  // on it before the SBPS endpoint and the listeners start (owner 2026-12-12 startup order).
  void WaitWriteGateDecided() const;
  std::thread::id l5_thread_id() const;
  const NativeLoopGrowthKit& kit() const noexcept { return *kit_; }

  struct Impl;  // implementation detail (native_agent_frame.cpp / native_growth_agents.cpp)

 private:
  std::shared_ptr<NativeDatabaseLoop> loop_;
  std::shared_ptr<const NativeLoopGrowthKit> kit_;
  std::unique_ptr<Impl> impl_;
};

// NEW (P4a, SB_FILESPACE_MANAGEMENT_API): the engine API's port onto one served database's agent frame.
class NativeL5FilespaceManagementPort final : public engine::internal_api::NativeFilespaceManagementPort {
 public:
  explicit NativeL5FilespaceManagementPort(NativeL5Controller* controller) noexcept : controller_(controller) {}
  core::platform::Uuid database_uuid() const noexcept override { return controller_ ? controller_->kit().database_uuid : core::platform::Uuid{}; }
  std::future<storage::database::FilespaceAddResult> SubmitFilespaceAdd(const engine::internal_api::NativeFilespaceAuthorization& a,
                                                                        const storage::database::FilespaceAddRequest& request) override {
    return controller_->SubmitFilespaceAdd(FilespaceAddAuthorization{a.principal_uuid, a.role_uuid}, request);
  }

 private:
  NativeL5Controller* controller_;
};

}  // namespace scratchbird::server
