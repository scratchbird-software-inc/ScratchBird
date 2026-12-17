// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_NATIVE_AGENT_FRAME (see native_agent_frame.hpp for the model). One translation unit: the thread base, the L5 controller, FCMA, PAMA and the
// growth worker, so a test target that defines SB_NATIVE_AGENT_TEST_SEAMS compiles exactly this file and its seams win over the library's (as the loop's do).

#include "native_agent_frame.hpp"

#include "allocation_map_index.hpp"
#include "core/catalog/catalog_isolation_profile.hpp"
#include "disk_device.hpp"
#include "filespace_page_zero.hpp"
#include "node_uuid_issuer.hpp"

#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <optional>
#include <chrono>
#include <exception>
#include <limits>
#include <random>

namespace scratchbird::server {

namespace pg = scratchbird::storage::page;
namespace dk = scratchbird::storage::disk;
using core::platform::Uuid;

const char* NativeAgentStateName(NativeAgentState state) noexcept {
  switch (state) {
    case NativeAgentState::created: return "created";
    case NativeAgentState::starting: return "starting";
    case NativeAgentState::running: return "running";
    case NativeAgentState::ended: return "ended";
    case NativeAgentState::failed: return "failed";
  }
  return "unknown";
}

#if defined(SB_NATIVE_AGENT_TEST_SEAMS)
namespace {
std::mutex g_seam_mutex;
std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> g_sink_wrapper;
std::function<void(const char*)> g_phase_hook;
std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> g_evidence_wrapper;
std::function<void(NativeLoopAgentPrincipals&)> g_agents_adjust;
}  // namespace
void SetNativeAgentPrincipalFactsAdjustForTest(std::function<void(NativeLoopAgentPrincipals&)> adjust) {
  std::lock_guard lock(g_seam_mutex);
  g_agents_adjust = std::move(adjust);
}
void SetNativeAgentEvidenceSinkWrapperForTest(
    std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> wrapper) {
  std::lock_guard lock(g_seam_mutex);
  g_evidence_wrapper = std::move(wrapper);
}
void SetNativeAgentSinkWrapperForTest(
    std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> wrapper) {
  std::lock_guard lock(g_seam_mutex);
  g_sink_wrapper = std::move(wrapper);
}
void SetNativeAgentPhaseHookForTest(std::function<void(const char* phase)> hook) {
  std::lock_guard lock(g_seam_mutex);
  g_phase_hook = std::move(hook);
}
#endif

namespace {

// ---- thread helpers ---------------------------------------------------------------------------------------------------------------------
void NameAndLowerThisThread(const std::string& name) noexcept {
  std::string shortened = name.substr(0, 15);
  (void)::pthread_setname_np(::pthread_self(), shortened.c_str());
  // Management work is background work (spec: efficiency_cpu_preferred; thread-pool design: lowered priority, background pool). Best effort: a failure changes
  // nothing about correctness, and no affinity is forced (a non-hybrid machine falls back to any admitted CPU).
  (void)::setpriority(PRIO_PROCESS, static_cast<id_t>(::syscall(SYS_gettid)), 10);
}

void PhaseHook(const char* phase) {
#if defined(SB_NATIVE_AGENT_TEST_SEAMS)
  std::function<void(const char*)> hook;
  {
    std::lock_guard lock(g_seam_mutex);
    hook = g_phase_hook;
  }
  if (hook) hook(phase);
#else
  (void)phase;
#endif
}

std::uint64_t NowUtcNs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

// The page identities of a growth come from the loop's issuer (internally locked).
class KitPageIssuer final : public pg::GrowthUuidIssuer {
 public:
  explicit KitPageIssuer(core::uuid::StandaloneUuidV7Issuer* issuer) : issuer_(issuer) {}
  Uuid NextUuidV7() override {
    const auto issued = issuer_ ? issuer_->Issue(core::platform::UuidKind::page) : core::uuid::StandaloneUuidV7Issue{};
    return issued.ok() ? issued.value->value : Uuid{};
  }

 private:
  core::uuid::StandaloneUuidV7Issuer* issuer_;
};

// ---- the sealed authorization receipt FCMA passes to its worker --------------------------------------------------------------------------
// FCMA reads policy and metrics in its short transaction and seals what it decided; the worker accepts nothing that is not sealed by THIS controller's key
// (a fabricated receipt or caller-supplied flag is ignored). The engine-side recheck of the policy and security epochs at the mutation lease is S8.
struct GrowthReceipt {
  std::uint64_t policy_generation = 0;
  Uuid principal_uuid, filespace_uuid, request_uuid;
  std::uint64_t pages = 0;
  std::uint64_t seal = 0;
};
std::uint64_t Seal(std::uint64_t key, const GrowthReceipt& r) {
  std::uint64_t h = 1469598103934665603ull ^ key;
  const auto mix = [&](const unsigned char* p, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
      h ^= p[i];
      h *= 1099511628211ull;
    }
  };
  mix(reinterpret_cast<const unsigned char*>(&r.policy_generation), sizeof(r.policy_generation));
  mix(r.principal_uuid.bytes.data(), 16);
  mix(r.filespace_uuid.bytes.data(), 16);
  mix(r.request_uuid.bytes.data(), 16);
  mix(reinterpret_cast<const unsigned char*>(&r.pages), sizeof(r.pages));
  return h;
}

// ---- EVIDENCE: typed audit-chain entries appended by an agent THREAD through its OWN management port (audit P3) ----------------------------------------------------
namespace ev = native_agent_evidence;
struct EvidenceActor {
  Uuid principal, agent_type, instance, run, filespace, policy_snapshot;
  std::uint64_t policy_generation = 0;
};
// One transaction's chain traffic (what its commit seal summarises).
struct EvidenceTxn {
  Uuid session, txn;
  std::uint64_t order = 0;
  std::uint32_t count = 0;
  std::uint64_t first = 0, last = 0;
  pg::AuditHash last_hash{};
};
std::uint64_t TriggerId(const std::string& t) noexcept {
  if (t == "low_water") return ev::kTriggerLowWater;
  if (t == "allocation_refused") return ev::kTriggerAllocationRefused;
  if (t == "reserve_used") return ev::kTriggerReserveUsed;
  if (t == "timer") return ev::kTriggerTimer;
  return ev::kTriggerCommand;
}
// The chain's append and seal for ONE writer (one sink = one descriptor). The serialized section is inside AuditChain::Append (one entry write + sync + publish);
// everything heavy (the spare page's allocation and formatting) runs here, OFF that section, before the append.
class EvidenceWriter {
 public:
  // `port`/`scope`: the chain write scope is installed on the agent's port ONLY around the chain calls below (and cleared after them, on the same thread), so the port is
  // exactly as strict during the growth itself as the growth proofs assume (a published map page is writable only inside the growth's own publication window).
  EvidenceWriter(pg::AuditChain* chain, dk::CarefulWriteSink* sink, dk::ManagementPort* port = nullptr, const dk::ManagementWriteScope* scope = nullptr)
      : chain_(chain), sink_(sink), port_(port), scope_(scope) {}
  pg::AuditChainCode Append(const EvidenceActor& actor, EvidenceTxn& txn, pg::AuditEntryKind kind, std::uint16_t outcome, const std::array<std::uint64_t, 16>& payload,
                            std::uint64_t* ordinal_out) noexcept {
    if (!chain_ || !sink_) return pg::AuditChainCode::failed_closed;
    pg::AuditAppendRequest request;
    request.management = true;
    Fill(request.entry, actor, txn, static_cast<std::uint16_t>(kind), outcome, 0);
    request.entry.payload = payload;
    return Submit(request, txn, ordinal_out);
  }
  // The commit seal: count, first and last ordinal and the last hash of this transaction's entries (design 3.3). Appended durably BEFORE the commit is requested.
  pg::AuditChainCode Seal(const EvidenceActor& actor, EvidenceTxn& txn, std::uint64_t* ordinal_out) noexcept {
    if (!chain_ || !sink_) return pg::AuditChainCode::failed_closed;
    pg::AuditAppendRequest request;
    request.management = true;
    Fill(request.entry, actor, txn, static_cast<std::uint16_t>(pg::AuditEntryKind::commit_seal), 0, pg::kAuditFlagFinalInTxn);
    pg::PackAuditSealPayload(txn.count, txn.first, txn.last, txn.last_hash, request.entry.payload);
    EvidenceTxn unchanged = txn;  // the seal itself is not counted in what it summarises
    const auto code = Submit(request, unchanged, ordinal_out);
    return code;
  }

 private:
  static void Fill(pg::AuditEntry& e, const EvidenceActor& a, const EvidenceTxn& t, std::uint16_t kind, std::uint16_t outcome, std::uint32_t flags) noexcept {
    e.kind = kind;
    e.event_time_utc_us = NowUtcNs() / 1000;
    e.flags = flags;
    e.outcome = outcome;
    e.transaction_uuid = t.txn;
    e.transaction_order = t.order;
    e.session_uuid = t.session;
    e.principal_uuid = a.principal;
    e.agent_type_uuid = a.agent_type;
    e.agent_instance_uuid = a.instance;
    e.run_uuid = a.run;
    e.subject_a_uuid = a.filespace;
    e.policy_uuid = a.policy_snapshot;
    e.policy_generation = a.policy_generation;
  }
  pg::AuditChainCode Submit(pg::AuditAppendRequest& request, EvidenceTxn& txn, std::uint64_t* ordinal_out) noexcept {
    struct ScopeGuard {
      dk::ManagementPort* port;
      ScopeGuard(dk::ManagementPort* p, const dk::ManagementWriteScope* scope) : port(p) {
        if (port && scope) port->AddWriteScope(scope);
      }
      ~ScopeGuard() {
        if (port) port->ClearWriteScopes();
      }
    } guard(port_, scope_);
    if (chain_->SpareNeeded()) (void)chain_->PrepareSpare(*sink_);  // off the serialized section; a failure shows up in the append itself
    const auto result = chain_->Append(*sink_, request);
    if (!result.ok()) return result.error;
    if (ordinal_out) *ordinal_out = result.ordinal;
    if (request.entry.kind != static_cast<std::uint16_t>(pg::AuditEntryKind::commit_seal)) {
      if (txn.count == 0) txn.first = result.ordinal;
      txn.last = result.ordinal;
      txn.last_hash = result.entry_hash;
      ++txn.count;
    }
    return pg::AuditChainCode::none;
  }
  pg::AuditChain* chain_;
  dk::CarefulWriteSink* sink_;
  dk::ManagementPort* port_;
  const dk::ManagementWriteScope* scope_;
};
std::string ChainCodeString(pg::AuditChainCode code) { return std::string(pg::AuditChainCodeString(code)); }

// ---- an agent's INTERNAL admission record: session + first transaction through the loop (the loop owns the thread-affine writer) ----------
struct InternalSession {
  bool ok = false;
  std::string code;  // the transaction request's specific code when !ok
  Uuid connection, session, attachment, txn_uuid;
  std::uint64_t order = 0;
};
InternalSession OpenInternalSession(NativeDatabaseLoop& loop, const NativeLoopGrowthKit& kit, const Uuid& principal) {
  InternalSession out;
  const auto issue = [](Uuid* id) {
    const auto v = core::uuid::IssueRuntimeIdentityV7();
    if (!v) return false;
    *id = *v;
    return true;
  };
  if (principal.is_nil()) {
    out.code = "AGENT.PRINCIPAL_NOT_PROVISIONED";
    return out;
  }
  NativeLoopSessionOpenRequest request;
  if (!issue(&request.connection_uuid) || !issue(&request.session_uuid) || !issue(&request.attachment_uuid)) {
    out.code = "AGENT.IDENTITY_ISSUE_FAILED";
    return out;
  }
  const auto now = NowUtcNs();
  request.connection.opened_at_utc_ns = now;
  request.connection.transport = storage::page::LedgerTransport::in_process;  // a thread of this process: no listener, no parser, no peer
  request.connection.peer_address_type = storage::page::LedgerPeerAddressType::none;
  request.session.principal_uuid = principal;  // OLD: L5's service principal for every agent; NEW (audit P4): the principal of the agent's OWN type
  request.session.policy_snapshot_uuid = kit.policy_snapshot_uuid;
  request.session.settings.isolation_profile = static_cast<std::uint8_t>(core::catalog::IsolationProfileKind::snapshot_stable);
  request.session.settings.read_only = false;
  request.session.opened_at_utc_ns = now;
  out.connection = request.connection_uuid;
  out.session = request.session_uuid;
  out.attachment = request.attachment_uuid;
  const auto opened = loop.SubmitOpenSession(std::move(request)).get();
  out.order = opened.begun_order;
  out.txn_uuid = opened.begun_uuid;
  if (!opened.ok()) {
    out.code = NativeLoopTransactionErrorCode(opened.error);
    return out;
  }
  out.ok = true;
  return out;
}

}  // namespace

// ============================================================================================================================================
// NativeAgentThread
// ============================================================================================================================================
NativeAgentThread::~NativeAgentThread() {
  RequestCancel();
  Join();
}

bool NativeAgentThread::Start(Body body, std::function<void()> on_end) {
  NativeAgentState expected = NativeAgentState::created;
  if (!state_.compare_exchange_strong(expected, NativeAgentState::starting)) return false;
  try {
    thread_ = std::thread([this, body = std::move(body), on_end = std::move(on_end)]() mutable {
      {
        std::lock_guard lock(id_mutex_);
        id_ = std::this_thread::get_id();
      }
      NameAndLowerThisThread(thread_name_);
      state_.store(NativeAgentState::running, std::memory_order_release);
      NativeAgentState final_state = NativeAgentState::ended;
      try {
        body(cancel_);
      } catch (const std::exception& e) {
        failure_ = e.what();
        final_state = NativeAgentState::failed;
      } catch (...) {
        failure_ = "unknown exception";
        final_state = NativeAgentState::failed;
      }
      state_.store(final_state, std::memory_order_release);
      if (on_end) on_end();  // the LAST act of the thread; it must not block
    });
  } catch (...) {
    state_.store(NativeAgentState::failed, std::memory_order_release);
    failure_ = "thread_launch_failed";
    return false;
  }
  return true;
}

void NativeAgentThread::Join() {
  if (thread_.joinable()) thread_.join();
}

std::thread::id NativeAgentThread::thread_id() const noexcept {
  std::lock_guard lock(id_mutex_);
  return id_;
}

// ============================================================================================================================================
// the controller's implementation
// ============================================================================================================================================
namespace {
constexpr std::size_t kEntryL5 = 0, kEntryFcma = 1, kEntryPama = 2, kEntryWorker = 3;
// How a mailbox request's reason names its trigger.
const char* TriggerName(pg::GrowthReason reason) noexcept {
  switch (reason) {
    case pg::GrowthReason::allocation_refused: return "allocation_refused";
    case pg::GrowthReason::reserve_used: return "reserve_used";
    case pg::GrowthReason::low_water: return "low_water";
  }
  return "unknown";
}
}  // namespace

struct NativeL5Controller::Impl {
  // ---- the sb_page_free_count producer (PAMA's allocation envelope feeds FCMA through this) ----
  struct PageMetrics final : public pg::FreeCountObserver {
    Impl* owner = nullptr;
    std::atomic<std::uint64_t> free{0}, total{0}, changes{0};
    std::atomic<std::int64_t> stamp_us{0};
    void FreeCountChanged(std::uint64_t free_pages, std::uint64_t total_pages) noexcept override {
      free.store(free_pages, std::memory_order_release);
      total.store(total_pages, std::memory_order_release);
      changes.fetch_add(1, std::memory_order_relaxed);
      stamp_us.store(owner->clock->NowUs(), std::memory_order_release);
    }
  };

  // One L3/L4 run's shared state: written by the run's thread, read by L5 after the join.
  struct RunState {
    NativeGrowthRunRecord rec;
  };
  struct Running {
    std::unique_ptr<NativeAgentThread> thread;
    std::shared_ptr<RunState> state;
    Uuid instance;
    std::int64_t started_us = 0, deadline_us = 0, cancel_sent_us = 0;
    bool cancel_sent = false, abandoned = false;
    std::string trigger, lane;
    std::uint64_t pages = 0;
    bool command = false, ignore_cooldown = false;
    Uuid command_request;
    int timer_phase = 0;  // 2 = this FCMA run is the T3 timer's second step
  };
  struct Retry {
    bool pending = false;
    std::string trigger, lane;
    std::uint64_t pages = 0;
    bool command = false, ignore_cooldown = false;
    Uuid command_request;
  };

  NativeL5Options opts;
  std::shared_ptr<NativeAgentClock> clock;
  std::shared_ptr<NativeDatabaseLoop> loop;
  std::shared_ptr<const NativeLoopGrowthKit> kit;
  NativeLoopAgentPrincipals agents;  // SB_NATIVE_AGENT_PRINCIPAL_FACTS: principals and rights per agent type (copied from the kit at Start)
  std::uint64_t seal_key = 0;
  PageMetrics metrics;

  // wake: its own tiny mutex so an agent thread's last act (Wake) can never block on L5's state lock
  std::mutex wake_m;
  std::condition_variable wake_cv;
  std::uint64_t events = 0, seen = 0;
  bool stopping = false;

  // state (L5 thread mutates; Snapshot reads) under state_m
  mutable std::mutex state_m;
  // SB_NATIVE_WRITE_GATE (SU-1): set once L5's gate pass is over (decided and run, or not run), or when L5 ends; WaitWriteGateDecided waits on it.
  std::mutex gate_m;
  std::condition_variable gate_cv;
  bool gate_done = false;
  // SB_NATIVE_WRITE_GATE_STARTUP_ONLY (SU-1 round 5): every end of the pass (run, decided without a pass, no PAMA, L5 ending) first SEALS
  // the loop's startup gate pass, so the primary's disposition is permanent before anyone (the server's startup, then SBPS) is told.
  void SignalGateDone() {
    if (loop) (void)loop->EndWriteGatePass();
    {
      std::lock_guard lock(gate_m);
      gate_done = true;
    }
    gate_cv.notify_all();
  }
  std::deque<NativeAgentCommand> commands;
  std::thread l5_thread;
  std::thread::id l5_id;
  bool l5_running = false;
  std::unique_ptr<Running> fcma, pama;
  std::vector<NativeGrowthRunRecord> runs;
  NativeAgentEntrySnapshot entries[4];
  std::int64_t next_timer_us = 0, success_cooldown_until_us = 0, refusal_until_us = 0, restart_backoff_until_us = 0;
  std::vector<std::int64_t> failure_times;
  Retry retry;
  bool pama_rerun = false, timer_pending = false;
  // SB_NATIVE_WRITE_GATE (SU-1, owner 2026-12-12 startup order): L5 opens each filespace's write gate once, after PAMA's first (mandatory)
  // reconciliation reports good; FCMA has no separate startup pass (the open verified the filespaces). Under state_m.
  bool gate_decided = false, gate_primary_open = false, gate_pending = false;
  std::vector<std::pair<Uuid, std::string>> gate_results;  // filespace -> "read_write" or the refusal code
  int timer_phase = 0;  // 1 while the PAMA step of a timer run is running
  std::atomic<bool> quarantined{false};
  std::atomic<std::uint64_t> index_rebuilds{0};
  std::uint64_t evidence_gaps = 0;  // under state_m
  bool degraded = false;            // under state_m
  std::string last_evidence_cause;  // under state_m
  std::uint64_t posts_taken = 0, commands_taken = 0, timer_runs = 0, deferred_by_cooldown = 0, deferred_by_backoff = 0;
  std::uint64_t fcma_started = 0, fcma_ended = 0, worker_started = 0, worker_ended = 0, pama_started = 0, pama_ended = 0;
  std::uint64_t cancels_sent = 0, drain_timeouts = 0, restarts = 0, restart_budget_exhausted = 0;
  // NEW (P4a, SB_FILESPACE_ADD_RUN): the running ADD worker (launched by an FCMA run, which ends without joining it; reaped here). Under state_m.
  std::unique_ptr<NativeAgentThread> add_worker;
  std::uint64_t add_started = 0, add_ended = 0;
  bool stopped = false;
  std::uint64_t last_deferral_stamp = 0;

  // ---- waking ----
  static void WakeThunk(void* self) noexcept { static_cast<Impl*>(self)->Wake(); }
  void Wake() noexcept {
    {
      std::lock_guard lock(wake_m);
      ++events;
    }
    wake_cv.notify_all();
  }

  std::int64_t Now() const noexcept { return clock->NowUs(); }
  std::uint32_t Page() const noexcept { return kit->page_size_bytes; }

  void NoteEntry(std::size_t index, const char* state, std::int64_t start_us, std::int64_t end_us, const std::string& result, std::thread::id id,
                 const Uuid& instance, const Uuid& parent) {
    auto& e = entries[index];
    e.state = state;
    if (start_us) {
      e.last_start_us = start_us;
      ++e.starts;
    }
    if (end_us) e.last_end_us = end_us;
    if (!result.empty()) e.last_result = result;
    if (id != std::thread::id{}) e.thread_id = id;
    if (!instance.is_nil()) e.instance_uuid = instance;
    if (!parent.is_nil()) e.parent_uuid = parent;
  }

  void PushRun(NativeGrowthRunRecord rec) {
    runs.push_back(std::move(rec));
    while (runs.size() > opts.run_record_capacity) runs.erase(runs.begin());
  }

  // ---- PAMA: the allocation envelope and the sb_page_free_count producer ----
  void InstallEnvelope() {
    const auto& p = opts.policy;
    const std::uint32_t P = Page();
    const std::uint64_t total = kit->index->total_pages();
    kit->index->SetReservePages(p.growth_enabled ? p.ReservePages(P) : 0);
    kit->index->SetLowWaterPages(p.growth_enabled ? p.LowWaterPages(P, total, kit->static_extent_pages) : 0);
    kit->index->SetFreeCountObserver(&metrics);
    metrics.FreeCountChanged(kit->index->free_count(), total);  // the first sample: the metric is fresh from now
  }

  void PamaBody(const std::atomic<bool>& cancel, const std::shared_ptr<RunState>& run) {
    auto& rec = run->rec;
    rec.fcma_thread = std::this_thread::get_id();  // (the run's own thread; the field is shared by the L3 records)
    rec.filespace_uuid = kit->filespace_uuid;
    rec.started_us = Now();
    if (cancel.load(std::memory_order_acquire)) {
      rec.outcome = "cancelled";
      rec.ended_us = Now();
      return;
    }
    InstallEnvelope();
    // Reconcile: the index's total must be the page-zero total (an uncertain commit leaves it stale). PAMA never grows; it only re-derives its own cache.
    dk::FileDevice device;
    const auto open = device.OpenServed(kit->lease, opts.database_path, dk::FileOpenMode::open_existing_read_only);
    if (open.ok()) {
      const auto zero = dk::ReadFilespacePageZeroFromOpenDevice(device, nullptr);
      if (zero.ok() && zero.record->total_pages != kit->index->total_pages()) {
        dk::FileDeviceCarefulWriteSink sink(device);
        const auto rebuilt = kit->index->Rebuild(sink, kit->map_binding);
        if (rebuilt == pg::AllocationWriteError::none) {
          index_rebuilds.fetch_add(1, std::memory_order_relaxed);
          quarantined.store(false, std::memory_order_release);
          rec.reconciled_index = true;
          InstallEnvelope();
        } else {
          rec.code = "AGENT.PAGE_MANAGER_REBUILD_FAILED";
        }
      }
      (void)device.Close();
    } else {
      rec.code = "AGENT.PAGE_MANAGER_DEVICE_UNAVAILABLE";
    }
    rec.free_pages_seen = kit->index->free_count();
    rec.total_pages_seen = kit->index->total_pages();
    rec.low_water_pages = kit->index->low_water_pages();
    rec.reserve_pages = kit->index->reserve_pages();
    rec.outcome = rec.code.empty() ? "reconciled" : "failed";
    rec.ended_us = Now();
  }

  // ---- the L4 growth worker ----
  // The worker's identity for evidence and sessions. OLD: L5's service principal for every agent. NEW (audit P4): the principal of the agent's OWN type. The L4 growth
  // worker has no binding row and no catalog constant (NativeLoopAgentPrincipals), so it acts under its parent FCMA's principal (the same task-group role) and its
  // entries carry a NIL agent type: the entry itself shows that the worker's own principal is unprovisioned (U.4, RED).
  EvidenceActor WorkerActor(const GrowthReceipt& receipt, const Uuid& instance) const {
    EvidenceActor a;
    // OLD: agents.fcma.principal_uuid and a NIL agent type (U.4). NEW (P4a, SB_AGENT_WORKER_TYPE_BINDING): the worker type's own principal and constant.
    a.principal = agents.growth_worker.principal_uuid;
    a.agent_type = agents.growth_worker.agent_type_uuid;
    a.instance = instance;
    a.run = receipt.request_uuid;
    a.filespace = receipt.filespace_uuid;
    a.policy_snapshot = kit->policy_snapshot_uuid;
    a.policy_generation = receipt.policy_generation;
    return a;
  }
  // OLD: agents.fcma (the worker acted under FCMA's principal). NEW (P4a, SB_AGENT_WORKER_TYPE_BINDING): the worker type's own principal.
  const NativeAgentPrincipalFact& WorkerFact() const { return agents.growth_worker; }

  // A growth evidence entry's payload from the run record (design 2.2).
  static std::array<std::uint64_t, 16> GrowthPayload(const NativeGrowthRunRecord& rec, std::uint64_t outcome, std::uint64_t agent_code) {
    std::array<std::uint64_t, 16> w{};
    w[0] = ev::Word0(TriggerId(rec.trigger), rec.lane == "urgent" ? ev::kLaneUrgent : ev::kLaneNormal, outcome, static_cast<std::uint64_t>(rec.grow.error), agent_code);
    w[1] = rec.free_pages_seen;
    w[2] = rec.total_pages_seen;
    w[3] = rec.low_water_pages;
    w[4] = rec.reserve_pages;
    w[5] = rec.requested_pages;
    w[6] = rec.grow.pages_added;
    w[7] = rec.grow.old_total_pages ? rec.grow.old_total_pages : rec.total_pages_seen;
    w[8] = rec.grow.new_total_pages;
    w[9] = rec.grow.map_pages_added;
    w[10] = rec.grow.bytes_added;
    w[14] = static_cast<std::uint64_t>(rec.started_us);
    w[15] = static_cast<std::uint64_t>(rec.ended_us);
    return w;
  }
  void NoteEvidenceGap(NativeGrowthRunRecord& rec, const std::string& cause) {
    rec.evidence_gap = true;
    rec.evidence_cause = cause;
    std::lock_guard lock(state_m);
    ++evidence_gaps;
    degraded = true;
    last_evidence_cause = cause;
  }

  // One session + one transaction of evidence (a refusal decided before any effect: ONE entry in ONE transaction, design 3.2 / Q13): open the internal session as the
  // principal, append the entry, seal, commit, end the session. Returns "" or the cause; a failure rolls the transaction back and nothing is committed.
  std::string SingleTransactionEvidence(EvidenceWriter& writer, EvidenceActor actor, pg::AuditEntryKind kind, std::uint16_t outcome,
                                        const std::array<std::uint64_t, 16>& payload, std::uint64_t* ordinal_out) {
    const InternalSession session = OpenInternalSession(*loop, *kit, actor.principal);
    if (!session.ok) return session.code;
    EvidenceTxn txn;
    txn.session = session.session;
    txn.txn = session.txn_uuid;
    txn.order = session.order;
    std::string cause;
    std::uint64_t seal_ordinal = 0;
    auto code = writer.Append(actor, txn, kind, outcome, payload, ordinal_out);
    if (code == pg::AuditChainCode::none) code = writer.Seal(actor, txn, &seal_ordinal);
    bool committed = false;
    if (code == pg::AuditChainCode::none) {
      NativeLoopCompleteRequest complete;
      complete.owner_key = session.session;
      complete.transaction_order = session.order;
      complete.completion = NativeLoopCompletion::commit;
      const auto done = loop->SubmitCompleteWork(complete).get();
      committed = done.ok() && done.committed;
      if (!committed) cause = NativeLoopTransactionErrorCode(done.error);
    } else {
      cause = ChainCodeString(code);
    }
    NativeLoopSessionEndRequest end;
    end.session_uuid = session.session;
    end.reason = storage::page::LedgerEndReason::closed_by_server;
    (void)loop->SubmitEndSession(end).get();  // rolls back whatever is still open
    return committed ? std::string() : (cause.empty() ? std::string("AGENT.EVIDENCE.REQUESTED_NOT_COMMITTED") : cause);
  }

  // The worker's own management port: opened ON THIS THREAD (its own descriptor from the native route owner's lease), with the chain write scope installed, and
  // closed on it by the destructor. Page zero's published total is read through a read-only served duplicate. Returns "" or the specific code.
  struct WorkerPort {
    dk::ManagementPort port;
    std::optional<pg::AuditManagementWriteScope> scope;
    std::unique_ptr<dk::CarefulWriteSink> growth_wrapped, evidence_wrapped;
    dk::CarefulWriteSink* growth_io = nullptr;
    dk::CarefulWriteSink* evidence_io = nullptr;
    std::uint64_t published_total = 0;
    ~WorkerPort() { (void)port.Close(); }
  };
  std::string OpenWorkerPort(WorkerPort& wp) {
    const std::uint32_t P = Page();
    dk::FileDevice reader;
    const auto opened = reader.OpenServed(kit->lease, opts.database_path, dk::FileOpenMode::open_existing_read_only);
    if (!opened.ok()) return "AGENT.GROWTH_DEVICE_UNAVAILABLE";
    const auto zero = dk::ReadFilespacePageZeroFromOpenDevice(reader, nullptr);
    const bool zero_ok = zero.ok();
    if (zero_ok) wp.published_total = zero.record->total_pages;
    (void)reader.Close();
    if (!zero_ok) return "STORAGE.GROWTH.PAGE_ZERO_UNREADABLE";
    if (!wp.port.Open(kit->lease, opts.database_path, P, wp.published_total).ok()) return "AGENT.GROWTH_PORT_UNAVAILABLE";
    // The chain write scope is created here but installed on the port only around the evidence calls (EvidenceWriter): never during the growth.
    if (kit->audit_chain) wp.scope.emplace(*kit->audit_chain, *kit->index);
    wp.growth_io = &wp.port;
    wp.evidence_io = &wp.port;
#if defined(SB_NATIVE_AGENT_TEST_SEAMS)
    {
      std::function<std::unique_ptr<dk::CarefulWriteSink>(dk::CarefulWriteSink&)> growth_wrapper, evidence_wrapper;
      {
        std::lock_guard lock(g_seam_mutex);
        growth_wrapper = g_sink_wrapper;
        evidence_wrapper = g_evidence_wrapper;
      }
      if (growth_wrapper) {
        wp.growth_wrapped = growth_wrapper(wp.port);
        if (wp.growth_wrapped) wp.growth_io = wp.growth_wrapped.get();
      }
      if (evidence_wrapper) {
        wp.evidence_wrapped = evidence_wrapper(wp.port);
        if (wp.evidence_wrapped) wp.evidence_io = wp.evidence_wrapped.get();
      }
    }
#endif
    return {};
  }

  void WorkerBody(const std::atomic<bool>& cancel, const std::shared_ptr<RunState>& run, const GrowthReceipt& receipt) {
    auto& rec = run->rec;
    rec.worker_thread = std::this_thread::get_id();
    PhaseHook("worker_begin");
    const auto finish = [&](const char* outcome, const std::string& code) {
      rec.outcome = outcome;
      if (!code.empty()) rec.code = code;
    };
    if (cancel.load(std::memory_order_acquire)) return finish("cancelled", "STORAGE.GROWTH.CANCELLED");
    if (receipt.seal != Seal(seal_key, receipt) || receipt.filespace_uuid != kit->filespace_uuid)
      return finish("refused", "AGENT.AUTHORIZATION_RECEIPT_INVALID");  // a forged receipt is not evidence of an action: nothing is written
    const auto& fact = WorkerFact();
    const EvidenceActor actor = WorkerActor(receipt, rec.worker_instance);
    if (actor.principal.is_nil()) {
      rec.transaction_code = "AGENT.PRINCIPAL_NOT_PROVISIONED";
      return finish("transaction_unavailable", rec.transaction_code);
    }
    // The management port is opened BEFORE the request is written and stays open through the outcome seal.
    WorkerPort wp;
    if (const auto open_code = OpenWorkerPort(wp); !open_code.empty()) return finish("failed", open_code);
    EvidenceWriter writer(kit->audit_chain, wp.evidence_io, &wp.port, wp.scope ? &*wp.scope : nullptr);

    // ---- authorization (audit P4, owner decision): growth = FILESPACE_LIFECYCLE_CONTROL + OBS_AGENT_CONTROL_INTERNAL on the worker's principal. NOT approve/control.
    // A refusal is evidence when the principal may append evidence; without that right nothing can be written and the run is refused fail-closed.
    if (!fact.right_evidence_append) {
      rec.evidence_cause = "AGENT.EVIDENCE.APPEND_DENIED";
      return finish("refused", "AGENT.EVIDENCE.APPEND_DENIED");
    }
    if (!fact.right_lifecycle_control || !fact.right_control_internal) {
      rec.requested_pages = receipt.pages;
      std::uint64_t ordinal = 0;
      const auto cause = SingleTransactionEvidence(writer, actor, pg::AuditEntryKind::growth_refused, ev::kOutcomeRefused,
                                                   GrowthPayload(rec, ev::kOutcomeRefused, ev::kCodeAuthorizationDenied), &ordinal);
      rec.evidence_outcome_ordinal = ordinal;
      if (!cause.empty()) rec.evidence_cause = cause;
      return finish("refused", "AGENT.AUTHORIZATION_DENIED");
    }

    // ---- transaction A: growth_requested + seal, then commit-and-begin. The growth runs ONLY if this commit succeeded.
    const InternalSession session = OpenInternalSession(*loop, *kit, actor.principal);
    rec.worker_txn_order = session.order;
    rec.worker_txn_uuid = session.txn_uuid;
    rec.worker_session_uuid = session.session;
    if (!session.ok) {
      rec.transaction_code = session.code;
      return finish("transaction_unavailable", session.code);
    }
    EvidenceTxn txn;
    txn.session = session.session;
    txn.txn = session.txn_uuid;
    txn.order = session.order;
    rec.requested_pages = receipt.pages;
    const auto end_session = [&] {
      NativeLoopSessionEndRequest end;
      end.session_uuid = session.session;
      end.reason = storage::page::LedgerEndReason::closed_by_server;
      const auto ended = loop->SubmitEndSession(end).get();
      rec.worker_session_ended = ended.ok();
      if (!ended.ok() && rec.transaction_code.empty()) rec.transaction_code = NativeLoopTransactionErrorCode(ended.error);
    };
    const auto request_failed = [&](const std::string& cause) {
      rec.evidence_cause = cause;
      end_session();  // ends the session: the loop rolls back the transaction still open
      finish("refused", "AGENT.EVIDENCE.REQUESTED_NOT_COMMITTED");
    };
    auto code = writer.Append(actor, txn, pg::AuditEntryKind::growth_requested, 0, GrowthPayload(rec, 0, 0), &rec.evidence_requested_ordinal);
    if (code != pg::AuditChainCode::none) return request_failed(ChainCodeString(code));
    code = writer.Seal(actor, txn, &rec.evidence_seal_a_ordinal);
    if (code != pg::AuditChainCode::none) return request_failed(ChainCodeString(code));
    NativeLoopCompleteAndBeginRequest next;
    next.owner_key = session.session;
    next.transaction_order = session.order;
    next.completion = NativeLoopCompletion::commit;
    next.isolation_profile = static_cast<std::uint8_t>(core::catalog::IsolationProfileKind::snapshot_stable);
    next.identity.principal_uuid = actor.principal;
    next.identity.attachment_uuid = session.attachment;
    next.identity.session_uuid = session.session;
    const auto swapped = loop->SubmitCompleteAndBeginWork(next).get();
    if (!swapped.ok() || !swapped.committed) return request_failed(NativeLoopTransactionErrorCode(swapped.error));
    rec.worker_txn_a_committed = true;
    PhaseHook("after_request_commit");
    EvidenceTxn txn_b;
    txn_b.session = session.session;
    txn_b.txn = swapped.begun_uuid;
    txn_b.order = swapped.begun_order;
    rec.worker_txn_b_uuid = swapped.begun_uuid;
    rec.worker_txn_b_order = swapped.begun_order;

    // ---- the growth (the physical effect, outside transaction semantics: it stands whatever happens to the transactions)
    std::exception_ptr thrown;
    try {
      GrowthOutcomeFromWorker(rec, cancel, receipt, wp);
    } catch (...) {
      thrown = std::current_exception();
      rec.outcome = "failed";
      rec.code = "AGENT.WORKER_EXCEPTION";
    }
    PhaseHook("before_outcome");

    // ---- transaction B: the outcome entry (and the index reconciliation, when it ran) + seal, then commit. A failure AFTER the effect is an EVIDENCE GAP.
    bool outcome_written = false;
    if (!thrown) {
      std::uint16_t outcome = ev::kOutcomeRefused;
      pg::AuditEntryKind kind = pg::AuditEntryKind::growth_refused;
      if (rec.quarantined_after && !rec.grow.ok()) {
        outcome = ev::kOutcomeQuarantined;
        kind = pg::AuditEntryKind::growth_quarantined;
      } else if (rec.outcome == "grown") {
        outcome = ev::kOutcomeGrown;
        kind = pg::AuditEntryKind::growth_completed;
      } else if (rec.outcome == "cancelled") {
        outcome = ev::kOutcomeCancelled;
      } else if (rec.outcome == "failed") {
        outcome = ev::kOutcomeFailed;
      }
      rec.ended_us = Now();
      pg::AuditChainCode written = pg::AuditChainCode::none;
      if (rec.reconciled_index)
        written = writer.Append(actor, txn_b, pg::AuditEntryKind::growth_reconciled, ev::kOutcomeGrown, GrowthPayload(rec, ev::kOutcomeGrown, 0), nullptr);
      if (written == pg::AuditChainCode::none)
        written = writer.Append(actor, txn_b, kind, outcome, GrowthPayload(rec, outcome, 0), &rec.evidence_outcome_ordinal);
      if (written == pg::AuditChainCode::none) written = writer.Seal(actor, txn_b, &rec.evidence_seal_b_ordinal);
      outcome_written = written == pg::AuditChainCode::none;
      if (!outcome_written) rec.evidence_cause = ChainCodeString(written);
    }
    NativeLoopCompleteRequest complete;
    complete.owner_key = session.session;
    complete.transaction_order = txn_b.order;
    complete.completion = outcome_written ? NativeLoopCompletion::commit : NativeLoopCompletion::rollback;
    const auto completed = loop->SubmitCompleteWork(complete).get();
    rec.worker_txn_committed = outcome_written && completed.ok() && completed.committed;
    if (!completed.ok()) rec.transaction_code = NativeLoopTransactionErrorCode(completed.error);
    if (outcome_written && !rec.worker_txn_committed) {
      rec.evidence_cause = completed.ok() ? std::string("AGENT.EVIDENCE.REQUESTED_NOT_COMMITTED") : NativeLoopTransactionErrorCode(completed.error);
      outcome_written = false;
    }
    end_session();
    if (!outcome_written) {
      // The request is durable, the outcome is not: never silent, never faked. Distinct codes: after an attempted effect, or without one.
      const bool effect = rec.grow_attempted;
      NoteEvidenceGap(rec, rec.evidence_cause);
      if (!thrown) rec.code = effect ? "AGENT.EVIDENCE.AFTER_EFFECT_FAILED" : "AGENT.EVIDENCE.OUTCOME_NOT_RECORDED";  // the run's own outcome stays as it was
    }
    if (thrown) std::rethrow_exception(thrown);
    PhaseHook("after_grow");
  }

  // Declared out of line so the worker body reads top to bottom.
  void GrowthOutcomeFromWorker(NativeGrowthRunRecord& rec, const std::atomic<bool>& cancel, const GrowthReceipt& receipt, WorkerPort& wp);

  // ---- FCMA ----
  void FcmaBody(const std::atomic<bool>& cancel, const std::shared_ptr<RunState>& run, std::string trigger, std::string lane, std::uint64_t command_pages,
                bool is_command, const Uuid& command_request, NativeAgentThread* self);

  // ---- L5 ----
  // NEW (P4a): FCMA's ADD run: validate, launch the ADD worker (a task kind of the L4 growth worker) and END without joining it.
  void FcmaAddBody(const std::atomic<bool>& cancel, const std::shared_ptr<RunState>& run, std::shared_ptr<NativeFilespaceAddTask> task);
  void StartFcmaAdd(std::shared_ptr<NativeFilespaceAddTask> task);
  void L5Main();
  void ReapChildren();
  void MonitorDeadlines();
  void StartDueWork();
  void StartFcma(const std::string& trigger, const std::string& lane, std::uint64_t pages, bool command, bool ignore_cooldown, const Uuid& command_request,
                 int timer_phase);
  void StartPama(int timer_phase);
  void OpenWriteGatesOnce();
  std::int64_t NextWakeUs();
  void DrainAll();
  void NoteFailureLocked(std::int64_t now);
};

// The growth itself (the physical effect on this thread through the worker's own port). The transactions around it are WorkerBody's (evidence flow).
void NativeL5Controller::Impl::GrowthOutcomeFromWorker(NativeGrowthRunRecord& rec, const std::atomic<bool>& cancel, const GrowthReceipt& receipt, WorkerPort& wp) {
  const std::uint32_t P = Page();
  const auto& policy = opts.policy;
  const auto finish = [&](const char* outcome, const std::string& code) {
    rec.outcome = outcome;
    if (!code.empty()) rec.code = code;
  };
  auto& port = wp.port;
  dk::CarefulWriteSink* io = wp.growth_io;
  const auto zero_total = wp.published_total;
  // Decision 10: after an uncertain commit the grower refuses INDEX_STALE until the agent re-derives the index (Reset+Build as ONE step under the allocation
  // mutex). Done BEFORE the attempt, from page zero and the chain.
  if (quarantined.load(std::memory_order_acquire) || kit->index->total_pages() != zero_total) {
    const auto rebuilt = kit->index->Rebuild(port, kit->map_binding);
    if (rebuilt == pg::AllocationWriteError::none) {
      rec.reconciled_index = true;
      index_rebuilds.fetch_add(1, std::memory_order_relaxed);
      quarantined.store(false, std::memory_order_release);
      const std::uint64_t total = kit->index->total_pages();
      kit->index->SetLowWaterPages(policy.growth_enabled ? policy.LowWaterPages(P, total, kit->static_extent_pages) : 0);
    } else {
      finish("failed", "AGENT.GROWTH_INDEX_REBUILD_FAILED");
    }
  }
  if (rec.outcome.empty()) {
    KitPageIssuer ids(kit->issuer);
    pg::GrowthEnvironment env;
    env.io = io;
    env.port = &port;
    env.index = kit->index;
    env.binding = kit->map_binding;
    env.binding.index = nullptr;
    env.bootstrap = {kit->database_uuid, kit->filespace_uuid, kit->page_profile_uuid};
    env.page_size_bytes = P;
    env.ids = &ids;
    env.host_path = opts.database_path;
    env.cancel = &cancel;
    pg::NativeFilespaceGrower grower(std::move(env));
    pg::GrowthPolicy gp;
    gp.max_total_pages = policy.max_total_bytes / P;
    gp.max_pages_per_action = policy.max_bytes_per_action / P;
    gp.max_maps_per_growth = policy.max_maps_per_turn;
    gp.io_chunk_bytes = policy.io_chunk_bytes;
    gp.device_free_space_reserve_bytes = policy.host_free_space_reserve_bytes;
    gp.require_native_reservation = policy.require_native_reservation;
    pg::GrowthOperationRequest request;
    request.request_uuid = receipt.request_uuid;
    request.filespace_uuid = receipt.filespace_uuid;
    request.mode = pg::GrowthMode::by_pages;
    request.value = receipt.pages;
    // SB_NATIVE_WRITE_GATE (SU-1 follow-on item 6): growth writes the TARGET filespace's pages; its own gate decides (primary or member).
    // OLD: only the primary's gate was checked (through the worker's transaction begin).
    if (!loop->FilespaceWritable(receipt.filespace_uuid)) return finish("refused", "DATABASE.WRITE_GATE_CLOSED");  // its outcome evidence follows
    PhaseHook("before_grow");
    rec.grow_attempted = true;
    rec.worker_thread = std::this_thread::get_id();
    rec.grow = grower.Grow(request, gp);
    // An uncertain effect (a write or sync failed at G3-G6, or the page-zero readback differed) or a publication that failed after the commit leaves the
    // allocation index unproven against the file: quarantine until the re-derivation above.
    if (rec.grow.uncertain_effect || rec.grow.error == pg::GrowthError::publish_failed || rec.grow.error == pg::GrowthError::index_stale) {
      quarantined.store(true, std::memory_order_release);
      rec.quarantined_after = true;
    }
    if (rec.grow.ok()) finish("grown", "");
    else if (rec.grow.error == pg::GrowthError::cancelled) finish("cancelled", pg::GrowthErrorCode(rec.grow.error));
    else finish("refused", pg::GrowthErrorCode(rec.grow.error));
    if (rec.grow.error == pg::GrowthError::publish_failed) rec.outcome = "grown";  // the commit happened; only the in-memory publication did not
  }
  if (rec.outcome.empty()) finish("failed", "AGENT.GROWTH_NO_OUTCOME");
}

// The FCMA (L3, one per node): reads policy and metrics in ONE short read-only snapshot scope, decides, seals the receipt, spawns ITS OWN L4 worker, waits for it
// (forwarding a cancel), and ends. It never allocates a page.
void NativeL5Controller::Impl::FcmaBody(const std::atomic<bool>& cancel, const std::shared_ptr<RunState>& run, std::string trigger, std::string lane,
                                        std::uint64_t command_pages, bool is_command, const Uuid& command_request, NativeAgentThread* self) {
  (void)self;
  auto& rec = run->rec;
  const std::uint32_t P = Page();
  const auto& policy = opts.policy;
  rec.trigger = trigger;
  rec.lane = lane;
  rec.fcma_thread = std::this_thread::get_id();
  rec.filespace_uuid = kit->filespace_uuid;
  rec.principal_uuid = agents.fcma.principal_uuid;  // OLD: L5's principal; NEW (audit P4): FCMA's own
  rec.started_us = Now();
  const auto finish = [&](const char* outcome, const std::string& code) {
    rec.outcome = outcome;
    if (!code.empty()) rec.code = code;
    rec.ended_us = Now();
  };
  if (cancel.load(std::memory_order_acquire)) return finish("cancelled", "STORAGE.GROWTH.CANCELLED");

  // ONE short MGA read: a snapshot-point scope (no header, no write, no transaction number). Refused (queue full, not serving) = later; never crowds users out.
  NativeLoopReadTransaction captured{};
  const auto scope = loop->RunInEngineReadTransaction([&](const NativeLoopReadTransaction& t) { captured = t; }, NativeLoopReadScopeMode::snapshot_point);
  if (!scope.ok()) {
    rec.transaction_code = NativeLoopTransactionErrorCode(scope.begin.ok() ? scope.complete.error : scope.begin.error);
    return finish("transaction_unavailable", rec.transaction_code);
  }
  rec.fcma_snapshot_next = scope.snapshot_next_transaction;

  // policy + metrics (the table is the policy source; sb_page_free_count is PAMA's producer)
  const std::uint64_t total = kit->index->total_pages(), free_now = kit->index->free_count();
  const std::uint64_t reserve = kit->index->reserve_pages(), low_water = policy.LowWaterPages(P, total, kit->static_extent_pages);
  rec.free_pages_seen = free_now;
  rec.total_pages_seen = total;
  rec.low_water_pages = low_water;
  rec.reserve_pages = reserve;
  const std::int64_t stamp = metrics.stamp_us.load(std::memory_order_acquire);
  if (!is_command && (stamp == 0 || Now() - stamp > static_cast<std::int64_t>(policy.metric_max_age_us)))
    return finish("metric_stale", "FILESPACE_AGENT.METRIC_STALE");
  if (!is_command && !policy.growth_enabled) {
    // A refusal decided BEFORE any effect: ONE growth_refused entry in ONE transaction, written by FCMA as ITS OWN principal through its own port (design 3.2).
    const auto& fact = agents.fcma;
    if (!fact.principal_uuid.is_nil() && fact.right_evidence_append) {
      WorkerPort fp;
      if (OpenWorkerPort(fp).empty()) {
        EvidenceWriter writer(kit->audit_chain, fp.evidence_io, &fp.port, fp.scope ? &*fp.scope : nullptr);
        EvidenceActor actor;
        actor.principal = fact.principal_uuid;
        actor.agent_type = fact.agent_type_uuid;
        actor.instance = rec.fcma_instance;
        {
          const auto id = core::uuid::IssueRuntimeIdentityV7();
          if (id) actor.run = *id;
        }
        actor.filespace = kit->filespace_uuid;
        actor.policy_snapshot = kit->policy_snapshot_uuid;
        actor.policy_generation = policy.generation;
        const auto cause = SingleTransactionEvidence(writer, actor, pg::AuditEntryKind::growth_refused, ev::kOutcomeRefused,
                                                     GrowthPayload(rec, ev::kOutcomeRefused, ev::kCodeRecommendOnly), &rec.evidence_outcome_ordinal);
        if (!cause.empty()) rec.evidence_cause = cause;
      }
    } else {
      rec.evidence_cause = fact.principal_uuid.is_nil() ? "AGENT.PRINCIPAL_NOT_PROVISIONED" : "AGENT.EVIDENCE.APPEND_DENIED";
    }
    return finish("refused", "FILESPACE_AGENT.ACTION_RECOMMEND_ONLY");
  }
  const bool urgent_trigger = lane == "urgent" && trigger != "timer";
  if (!is_command && free_now > low_water && !(urgent_trigger && free_now <= reserve)) return finish("no_action", "");
  std::uint64_t pages = is_command && command_pages ? command_pages : policy.IncrementPages(P);
  rec.requested_pages = pages;

  GrowthReceipt receipt;
  receipt.policy_generation = policy.generation;
  receipt.principal_uuid = agents.fcma.principal_uuid;
  receipt.filespace_uuid = kit->filespace_uuid;
  if (is_command && !command_request.is_nil()) {
    receipt.request_uuid = command_request;
  } else {
    const auto id = core::uuid::IssueRuntimeIdentityV7();
    if (!id) return finish("failed", "AGENT.IDENTITY_ISSUE_FAILED");
    receipt.request_uuid = *id;
  }
  receipt.pages = pages;
  receipt.seal = Seal(seal_key, receipt);
  rec.request_uuid = receipt.request_uuid;

  // FCMA's OWN L4 worker (L5 never launches it). FCMA waits for it, forwards a cancel, and does not end before it has ended.
  struct WorkerShared {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
  };
  auto shared = std::make_shared<WorkerShared>();
  auto worker_run = std::make_shared<RunState>();
  // The worker's evidence carries the run's context (what FCMA saw and decided); the worker's own record starts from it.
  worker_run->rec.trigger = rec.trigger;
  worker_run->rec.lane = rec.lane;
  worker_run->rec.free_pages_seen = rec.free_pages_seen;
  worker_run->rec.total_pages_seen = rec.total_pages_seen;
  worker_run->rec.low_water_pages = rec.low_water_pages;
  worker_run->rec.reserve_pages = rec.reserve_pages;
  worker_run->rec.requested_pages = rec.requested_pages;
  worker_run->rec.started_us = rec.started_us;
  worker_run->rec.filespace_uuid = rec.filespace_uuid;
  worker_run->rec.principal_uuid = rec.principal_uuid;
  auto worker = std::make_unique<NativeAgentThread>(kAgentTypeGrowthWorker, "sb-l4-growth");
  const auto worker_instance = core::uuid::IssueRuntimeIdentityV7();
  if (worker_instance) {
    rec.worker_instance = *worker_instance;
    worker_run->rec.worker_instance = *worker_instance;
  }
  {
    std::lock_guard lock(state_m);
    ++worker_started;
    NoteEntry(kEntryWorker, "running", Now(), 0, "", std::thread::id{}, rec.worker_instance, rec.fcma_instance);
  }
  const bool started = worker->Start(
      [this, worker_run, receipt](const std::atomic<bool>& worker_cancel) { WorkerBody(worker_cancel, worker_run, receipt); },
      [shared] {
        {
          std::lock_guard lock(shared->m);
          shared->done = true;
        }
        shared->cv.notify_all();
      });
  if (!started) return finish("failed", "AGENT.WORKER_LAUNCH_FAILED");
  bool cancel_forwarded = false;
  {
    std::unique_lock lock(shared->m);
    while (!shared->done) {
      // The cancel flag of this FCMA is forwarded to its worker, which honours it at its own boundaries (never forced).
      if (cancel.load(std::memory_order_acquire) && !cancel_forwarded) {
        worker->RequestCancel();
        cancel_forwarded = true;
      }
      shared->cv.wait_for(lock, std::chrono::milliseconds(20), [&] { return shared->done; });
    }
  }
  worker->Join();
  {
    std::lock_guard lock(state_m);
    ++worker_ended;
    NoteEntry(kEntryWorker, worker->state() == NativeAgentState::failed ? "failed" : "ended", 0, Now(), worker_run->rec.outcome, worker->thread_id(),
              Uuid{}, Uuid{});
  }
  // The worker's record is part of this run (the worker is FCMA's).
  const auto worker_thread = worker_run->rec.worker_thread;
  const auto worker_instance_saved = rec.worker_instance;
  rec.evidence_requested_ordinal = worker_run->rec.evidence_requested_ordinal;
  rec.evidence_seal_a_ordinal = worker_run->rec.evidence_seal_a_ordinal;
  rec.evidence_outcome_ordinal = worker_run->rec.evidence_outcome_ordinal;
  rec.evidence_seal_b_ordinal = worker_run->rec.evidence_seal_b_ordinal;
  rec.worker_txn_b_uuid = worker_run->rec.worker_txn_b_uuid;
  rec.worker_txn_b_order = worker_run->rec.worker_txn_b_order;
  rec.worker_txn_a_committed = worker_run->rec.worker_txn_a_committed;
  rec.evidence_cause = worker_run->rec.evidence_cause;
  rec.evidence_gap = worker_run->rec.evidence_gap;
  rec.worker_session_uuid = worker_run->rec.worker_session_uuid;
  rec.grow = worker_run->rec.grow;
  rec.grow_attempted = worker_run->rec.grow_attempted;
  rec.reconciled_index = worker_run->rec.reconciled_index;
  rec.quarantined_after = worker_run->rec.quarantined_after;
  rec.worker_txn_order = worker_run->rec.worker_txn_order;
  rec.worker_txn_uuid = worker_run->rec.worker_txn_uuid;
  rec.worker_thread = worker_thread;
  rec.worker_instance = worker_instance_saved;
  rec.worker_txn_committed = worker_run->rec.worker_txn_committed;
  rec.worker_session_ended = worker_run->rec.worker_session_ended;
  rec.transaction_code = worker_run->rec.transaction_code;
  rec.cancel_observed = cancel_forwarded ? 1 : 0;
  if (worker->state() == NativeAgentState::failed) return finish("failed", "AGENT.WORKER_FAILED");
  finish(worker_run->rec.outcome.empty() ? "failed" : worker_run->rec.outcome.c_str(), worker_run->rec.code);
}

// ---- L5 ----------------------------------------------------------------------------------------------------------------------------------
// ---- ADD FILESPACE (P4a, SB_FILESPACE_ADD_RUN) --------------------------------------------------------------------------------------------
void NativeL5Controller::Impl::FcmaAddBody(const std::atomic<bool>& cancel, const std::shared_ptr<RunState>& run,
                                           std::shared_ptr<NativeFilespaceAddTask> task) {
  auto& rec = run->rec;
  rec.trigger = "filespace_add";
  rec.lane = "normal";
  rec.fcma_thread = std::this_thread::get_id();
  rec.filespace_uuid = kit->filespace_uuid;
  rec.principal_uuid = agents.fcma.principal_uuid;
  rec.request_uuid = task->request.request_uuid;
  rec.started_us = Now();
  const auto finish = [&](const char* outcome, const std::string& code) {
    rec.outcome = outcome;
    rec.code = code;
    rec.ended_us = Now();
  };
  const auto refuse = [&](storage::database::FilespaceAddCode code) {
    storage::database::FilespaceAddResult result;
    result.code = code;
    result.request_uuid = task->request.request_uuid;
    task->done.set_value(result);
    // "add_refused", not "refused": an ADD refusal must not start the GROWTH refusal back-off (ReapChildren keys on the outcome)
    finish("add_refused", std::string(storage::database::FilespaceAddCodeName(code)));
  };
  if (cancel.load(std::memory_order_acquire)) return refuse(storage::database::FilespaceAddCode::cancelled);
  // FCMA decides: the shape (no I/O) here; everything else is the worker's (it reads the committed state in its own transaction).
  if (const auto shape = storage::database::CheckFilespaceAddRequestShape(task->request, kit->database_uuid); shape != storage::database::FilespaceAddCode::none)
    return refuse(shape);
  auto worker = std::make_unique<NativeAgentThread>(kAgentTypeGrowthWorker, "sb-l4-growth");
  Uuid instance;
  if (const auto id = core::uuid::IssueRuntimeIdentityV7()) instance = *id;
  rec.worker_instance = instance;
  FilespaceAddRunInputs inputs;
  inputs.loop = loop.get();
  inputs.kit = kit.get();
  inputs.database_path = opts.database_path;
  inputs.actor = agents.growth_worker;
  inputs.instance_uuid = instance;
  inputs.run_uuid = task->request.request_uuid;
  inputs.policy_generation = opts.policy.generation;
  inputs.authorization = task->authorization;
  inputs.request = task->request;
  // the worker keeps the loop and the kit alive through the shared pointers it captures (L5 joins it before either goes away)
  auto keep_loop = loop;
  auto keep_kit = kit;
  auto* raw = worker.get();
  const bool started = worker->Start(
      [task, inputs, keep_loop, keep_kit, raw](const std::atomic<bool>& worker_cancel) mutable {
        inputs.cancel = &worker_cancel;
        (void)raw;
        task->done.set_value(RunFilespaceAdd(inputs));
      },
      [this] { Wake(); });
  if (!started) return refuse(storage::database::FilespaceAddCode::database_unavailable);
  {
    std::lock_guard lock(state_m);
    add_worker = std::move(worker);
    ++add_started;
    ++worker_started;
    NoteEntry(kEntryWorker, "running", Now(), 0, "", std::thread::id{}, instance, rec.fcma_instance);
  }
  finish("handed_off", "");  // FCMA ends here; the worker runs on (not joined by FCMA)
}

void NativeL5Controller::Impl::StartFcmaAdd(std::shared_ptr<NativeFilespaceAddTask> task) {
  auto running = std::make_unique<Running>();
  running->state = std::make_shared<RunState>();
  running->thread = std::make_unique<NativeAgentThread>(kAgentTypeFcma, "sb-fcma");
  if (const auto instance = core::uuid::IssueRuntimeIdentityV7()) running->instance = *instance;
  running->started_us = Now();
  running->deadline_us = running->started_us + static_cast<std::int64_t>(opts.policy.max_runtime_us);
  running->trigger = "filespace_add";
  running->lane = "normal";
  running->command = true;
  running->state->rec.fcma_instance = running->instance;
  auto state = running->state;
  const bool ok = running->thread->Start([this, state, task](const std::atomic<bool>& cancel) { FcmaAddBody(cancel, state, task); },
                                         [this] { Wake(); });
  if (!ok) {
    storage::database::FilespaceAddResult result;
    result.code = storage::database::FilespaceAddCode::database_unavailable;
    task->done.set_value(result);
    return;
  }
  std::lock_guard lock(state_m);
  ++fcma_started;
  entries[kEntryFcma].abandoned = false;
  NoteEntry(kEntryFcma, "running", running->started_us, 0, "", std::thread::id{}, running->instance, entries[kEntryL5].instance_uuid);
  entries[kEntryFcma].deadline_us = running->deadline_us;
  fcma = std::move(running);
}

void NativeL5Controller::Impl::StartPama(int timer_phase_arg) {
  auto running = std::make_unique<Running>();
  running->state = std::make_shared<RunState>();
  running->thread = std::make_unique<NativeAgentThread>(kAgentTypePama, "sb-pama");
  const auto instance = core::uuid::IssueRuntimeIdentityV7();
  if (instance) running->instance = *instance;
  running->started_us = Now();
  running->deadline_us = running->started_us + static_cast<std::int64_t>(opts.policy.max_runtime_us);
  running->timer_phase = timer_phase_arg;
  running->state->rec.fcma_instance = running->instance;
  auto state = running->state;
  const bool ok = running->thread->Start([this, state](const std::atomic<bool>& cancel) { PamaBody(cancel, state); }, [this] { Wake(); });
  if (!ok) return;
  {
    std::lock_guard lock(state_m);
    ++pama_started;
    NoteEntry(kEntryPama, "running", running->started_us, 0, "", std::thread::id{}, running->instance, entries[kEntryL5].instance_uuid);
    entries[kEntryPama].deadline_us = running->deadline_us;
    timer_phase = timer_phase_arg;
    pama = std::move(running);
  }
}

void NativeL5Controller::Impl::StartFcma(const std::string& trigger, const std::string& lane, std::uint64_t pages, bool command, bool ignore_cooldown,
                                         const Uuid& command_request, int timer_phase_arg) {
  auto running = std::make_unique<Running>();
  running->state = std::make_shared<RunState>();
  running->thread = std::make_unique<NativeAgentThread>(kAgentTypeFcma, "sb-fcma");
  const auto instance = core::uuid::IssueRuntimeIdentityV7();
  if (instance) running->instance = *instance;
  running->started_us = Now();
  running->deadline_us = running->started_us + static_cast<std::int64_t>(opts.policy.max_runtime_us);
  running->trigger = trigger;
  running->lane = lane;
  running->pages = pages;
  running->command = command;
  running->ignore_cooldown = ignore_cooldown;
  running->command_request = command_request;
  running->timer_phase = timer_phase_arg;
  running->state->rec.fcma_instance = running->instance;
  auto state = running->state;
  auto* thread = running->thread.get();
  const bool ok = running->thread->Start(
      [this, state, trigger, lane, pages, command, command_request, thread](const std::atomic<bool>& cancel) {
        FcmaBody(cancel, state, trigger, lane, pages, command, command_request, thread);
      },
      [this] { Wake(); });
  if (!ok) return;
  std::lock_guard lock(state_m);
  ++fcma_started;
  entries[kEntryFcma].abandoned = false;
  NoteEntry(kEntryFcma, "running", running->started_us, 0, "", std::thread::id{}, running->instance, entries[kEntryL5].instance_uuid);
  entries[kEntryFcma].deadline_us = running->deadline_us;
  fcma = std::move(running);
}

void NativeL5Controller::Impl::NoteFailureLocked(std::int64_t now) {
  const auto& p = opts.policy;
  failure_times.push_back(now);
  failure_times.erase(std::remove_if(failure_times.begin(), failure_times.end(),
                                     [&](std::int64_t t) { return now - t > static_cast<std::int64_t>(p.restart_window_us); }),
                      failure_times.end());
  const std::size_t n = failure_times.size();
  if (n > p.restart_budget) {
    // Circuit open: the restart budget of the window is spent. The retry is dropped; the next trigger (a post, the timer) starts a new attempt after the max back-off.
    ++restart_budget_exhausted;
    retry.pending = false;
    restart_backoff_until_us = now + static_cast<std::int64_t>(p.restart_backoff_max_us);
    return;
  }
  std::uint64_t backoff = p.restart_backoff_us;
  for (std::size_t i = 1; i < n && backoff < p.restart_backoff_max_us; ++i) backoff *= 2;
  if (backoff > p.restart_backoff_max_us) backoff = p.restart_backoff_max_us;
  restart_backoff_until_us = now + static_cast<std::int64_t>(backoff);
}

// SB_NATIVE_WRITE_GATE (SU-1): the primary first, then every other read_only filespace of the open (a durable read_only one is never opened). Called on
// the L5 thread outside state_m (the gate is a loop request; the loop never calls the frame).
void NativeL5Controller::Impl::OpenWriteGatesOnce() {
  bool run = false;
  {
    std::lock_guard lock(state_m);
    if (!gate_decided) return;
    run = gate_pending;
    gate_pending = false;
  }
  if (!run) {  // decided without a pass (PAMA's first run not good: the gates stay closed), or already run
    SignalGateDone();
    return;
  }
  std::vector<std::pair<Uuid, std::string>> results;
  bool primary_open = false;
  for (const auto& e : loop->WriteGateEntries()) {
    if (e.disposition != NativeFilespaceDisposition::read_only) continue;
    const auto r = loop->SubmitOpenWriteGate(e.filespace_uuid).get();
    results.emplace_back(e.filespace_uuid, r.ok() ? std::string("read_write") : std::string(NativeLoopTransactionErrorCode(r.error)));
    if (e.primary && r.ok()) primary_open = true;
  }
  // The loop's own view decides: a primary already read_write before this pass is open too.
  primary_open = primary_open || loop->PrimaryWritable();
  {
    std::lock_guard lock(state_m);
    gate_primary_open = primary_open;
    for (auto& r : results) gate_results.push_back(std::move(r));
  }
  SignalGateDone();
}

void NativeL5Controller::Impl::ReapChildren() {
  std::unique_ptr<Running> done_fcma, done_pama;
  {
    std::unique_ptr<NativeAgentThread> done_add;
    {
      std::lock_guard lock(state_m);
      if (add_worker && add_worker->finished()) done_add = std::move(add_worker);
    }
    if (done_add) {
      done_add->Join();
      std::lock_guard lock(state_m);
      ++add_ended;
      ++worker_ended;
      NoteEntry(kEntryWorker, done_add->state() == NativeAgentState::failed ? "failed" : "ended", 0, Now(), "", done_add->thread_id(), Uuid{}, Uuid{});
    }
  }
  {
    std::lock_guard lock(state_m);
    if (fcma && fcma->thread->finished()) done_fcma = std::move(fcma);
    if (pama && pama->thread->finished()) done_pama = std::move(pama);
  }
  if (done_pama) {
    done_pama->thread->Join();  // finished: returns at once
    std::lock_guard lock(state_m);
    ++pama_ended;
    auto rec = done_pama->state->rec;
    rec.trigger = rec.trigger.empty() ? "page_manager_reconcile" : rec.trigger;
    NoteEntry(kEntryPama, done_pama->thread->state() == NativeAgentState::failed ? "failed" : "ended", 0, Now(), rec.outcome, done_pama->thread->thread_id(),
              Uuid{}, Uuid{});
    entries[kEntryPama].deadline_us = 0;
    if (done_pama->abandoned) entries[kEntryPama].abandoned = false;
    const bool first_good = !gate_decided && rec.outcome == "reconciled";
    const bool first = !gate_decided;
    PushRun(std::move(rec));
    if (timer_phase == 1) {  // the T3 timer's second step: FCMA reads the freshly refreshed metrics
      timer_phase = 0;
      timer_pending = true;
    }
    if (first) {
      gate_decided = true;
      gate_pending = first_good;
      if (!first_good) gate_results.emplace_back(kit->filespace_uuid, "AGENT.PAGE_MANAGER_STARTUP_NOT_GOOD");
    }
  }
  OpenWriteGatesOnce();
  if (done_fcma) {
    done_fcma->thread->Join();
    const auto now = Now();
    std::lock_guard lock(state_m);
    ++fcma_ended;
    auto rec = done_fcma->state->rec;
    if (rec.ended_us == 0) rec.ended_us = now;
    const bool thread_failed = done_fcma->thread->state() == NativeAgentState::failed;
    if (thread_failed && rec.outcome.empty()) {
      rec.outcome = "failed";
      rec.code = "AGENT.FCMA_FAILED";
    }
    NoteEntry(kEntryFcma, thread_failed ? "failed" : "ended", 0, now, rec.outcome + (rec.code.empty() ? "" : " " + rec.code), done_fcma->thread->thread_id(),
              Uuid{}, Uuid{});
    entries[kEntryFcma].deadline_us = 0;
    const std::string& o = rec.outcome;
    if (o == "grown") {
      success_cooldown_until_us = now + static_cast<std::int64_t>(opts.policy.success_cooldown_us);
      failure_times.clear();
      retry.pending = false;
      refusal_until_us = 0;
      pama_rerun = true;  // capacity_granted: PAMA reconciles its envelope against the larger file
    } else if (o == "refused") {
      refusal_until_us = now + static_cast<std::int64_t>(opts.policy.refusal_backoff_us);
      retry.pending = false;
    } else if (o == "cancelled") {
      // A DEADLINE cancel (L5 sent it) is a failure of the window: the run restarts by policy (restart count + 1, back-off). A shutdown cancel ends the story.
      retry.pending = false;
      if (done_fcma->cancel_sent) {
        retry.pending = true;
        retry.trigger = done_fcma->trigger;
        retry.lane = done_fcma->lane;
        retry.pages = done_fcma->pages;
        retry.command = done_fcma->command;
        retry.ignore_cooldown = done_fcma->ignore_cooldown;
        retry.command_request = done_fcma->command_request;
        NoteFailureLocked(now);
      }
    } else if (o == "failed" || o == "transaction_unavailable") {
      // the run did not complete its work and may have had no effect: restart by policy with back-off (the classification of the effect is the worker's record)
      const bool effect_unknown = rec.grow.uncertain_effect;
      (void)effect_unknown;
      retry.pending = true;
      retry.trigger = done_fcma->trigger;
      retry.lane = done_fcma->lane;
      retry.pages = done_fcma->pages;
      retry.command = done_fcma->command;
      retry.ignore_cooldown = done_fcma->ignore_cooldown;
      retry.command_request = done_fcma->command_request;
      NoteFailureLocked(now);  // may open the circuit (restart budget spent in the window): the retry is then dropped
    }
    PushRun(std::move(rec));
  }
}

void NativeL5Controller::Impl::MonitorDeadlines() {
  const auto now = Now();
  std::lock_guard lock(state_m);
  for (auto* running : {fcma.get(), pama.get()}) {
    if (!running || running->thread->finished()) continue;
    if (!running->cancel_sent && now >= running->deadline_us) {
      running->thread->RequestCancel();  // cooperative: a flag the agent checks (and forwards to its own L4)
      running->cancel_sent = true;
      running->cancel_sent_us = now;
      ++cancels_sent;
    } else if (running->cancel_sent && !running->abandoned && now >= running->cancel_sent_us + static_cast<std::int64_t>(opts.policy.cancel_grace_us)) {
      running->abandoned = true;  // not draining: noted for the L3's owner; the thread is NEVER forced (a close waits for it and is not clean)
      ++drain_timeouts;
      const std::size_t e = running == fcma.get() ? kEntryFcma : kEntryPama;
      entries[e].abandoned = true;
    }
  }
}

std::int64_t NativeL5Controller::Impl::NextWakeUs() {
  std::int64_t next = std::numeric_limits<std::int64_t>::max();
  std::lock_guard lock(state_m);
  const auto now = Now();
  if (opts.timer_enabled) next = std::min(next, next_timer_us);
  const bool mailbox_pending = [&] {
    pg::GrowthLane lane;
    return kit->mailbox->PeekLane(lane);
  }();
  if (mailbox_pending && !fcma) {
    if (now < success_cooldown_until_us) next = std::min(next, success_cooldown_until_us);
    if (now < refusal_until_us) next = std::min(next, refusal_until_us);
  }
  if (retry.pending && !fcma) next = std::min(next, restart_backoff_until_us);
  for (const auto* running : {fcma.get(), pama.get()}) {
    if (!running) continue;
    if (!running->cancel_sent) next = std::min(next, running->deadline_us);
    else if (!running->abandoned) next = std::min(next, running->cancel_sent_us + static_cast<std::int64_t>(opts.policy.cancel_grace_us));
  }
  return next;
}

void NativeL5Controller::Impl::StartDueWork() {
  {
    std::lock_guard lock(state_m);
    if (fcma || pama) {
      // FCMA and PAMA never overlap (the capacity request/response contract is sequential; PAMA's reconciliation must not race a growth's publication).
      return;
    }
  }
  const auto now = Now();
  // 1. a failed run's restart, by policy
  {
    Retry r;
    bool take = false;
    {
      std::lock_guard lock(state_m);
      if (retry.pending && now >= restart_backoff_until_us) {
        r = retry;
        retry.pending = false;
        ++restarts;
        entries[kEntryFcma].restarts++;
        take = true;
      }
    }
    if (take) return StartFcma(r.trigger, r.lane, r.pages, r.command, r.ignore_cooldown, r.command_request, 0);
  }
  // 2. PAMA's rerun after a growth (capacity_granted), or at the start of a timer run
  bool rerun = false;
  {
    std::lock_guard lock(state_m);
    rerun = pama_rerun;
    pama_rerun = false;
  }
  if (rerun) return StartPama(0);
  // 3. the second step of a timer run
  bool timer_fcma = false;
  {
    std::lock_guard lock(state_m);
    timer_fcma = timer_pending;
    timer_pending = false;
  }
  if (timer_fcma) {
    std::lock_guard lock(state_m);
    ++timer_runs;
  }
  if (timer_fcma) return StartFcma("timer", "normal", 0, false, false, Uuid{}, 2);
  // 4. an explicit command (the in-process message entry)
  {
    NativeAgentCommand command;
    bool have = false;
    {
      std::lock_guard lock(state_m);
      if (!commands.empty()) {
        command = commands.front();
        commands.pop_front();
        ++commands_taken;
        have = true;
      }
    }
    if (have) {
      if (command.kind == NativeAgentCommandKind::reconcile_page_manager) return StartPama(0);
      if (command.kind == NativeAgentCommandKind::filespace_add) {
        bool busy = false;
        {
          std::lock_guard lock(state_m);
          busy = add_worker != nullptr;
          if (busy) {
            // one ADD worker at a time: the command goes back to the queue's END (commands behind it still run; L5 is woken when the worker ends).
            // It was not taken: the counter is restored.
            commands.push_back(command);
            --commands_taken;
          }
        }
        if (busy) return;
        if (!command.add) return;
        return StartFcmaAdd(command.add);
      }
      bool backoff_block = false;
      {
        std::lock_guard lock(state_m);
        backoff_block = now < refusal_until_us && !command.ignore_cooldown;
        if (backoff_block) ++deferred_by_backoff;
      }
      if (backoff_block) {
        NativeGrowthRunRecord rec;
        rec.trigger = "command";
        rec.lane = "normal";
        rec.outcome = "refused";
        rec.code = "AGENT.COOLDOWN_ACTIVE";
        rec.started_us = rec.ended_us = now;
        rec.filespace_uuid = kit->filespace_uuid;
        std::lock_guard lock(state_m);
        PushRun(std::move(rec));
        return;
      }
      return StartFcma("command", "normal", command.pages, true, command.ignore_cooldown, command.request_uuid, 0);
    }
  }
  // 5. the mailbox (PAMA's capacity_extend, the chain-growth posts), priority lane first, cooldown and back-off by policy data
  {
    pg::GrowthLane lane;
    if (kit->mailbox->PeekLane(lane)) {
      const std::uint32_t P = Page();
      const bool emergency = kit->index->free_count() <= kit->index->reserve_pages();
      bool defer = false;
      {
        std::lock_guard lock(state_m);
        if (now < refusal_until_us) {
          defer = true;
          ++deferred_by_backoff;
        } else if (now < restart_backoff_until_us) {
          defer = true;
        } else if (now < success_cooldown_until_us && !(lane == pg::GrowthLane::urgent && emergency)) {
          defer = true;
          ++deferred_by_cooldown;
        }
      }
      if (!defer) {
        pg::GrowthMailRequest request;
        if (kit->mailbox->TryTake(request)) {
          {
            std::lock_guard lock(state_m);
            ++posts_taken;
          }
          return StartFcma(TriggerName(request.reason), request.lane == pg::GrowthLane::urgent ? "urgent" : "normal", request.requested_pages, false, false,
                           Uuid{}, 0);
        }
      }
    }
  }
  // 6. the timer (T3): PAMA refreshes the metric first, then FCMA decides
  {
    bool due = false;
    {
      std::lock_guard lock(state_m);
      if (opts.timer_enabled && now >= next_timer_us) {
        next_timer_us = now + static_cast<std::int64_t>(opts.policy.check_interval_us);
        due = true;
      }
    }
    if (due) return StartPama(1);
  }
}

void NativeL5Controller::Impl::DrainAll() {
  // Dependency-driven shutdown (registry section 15): the L4 worker is drained by the FCMA that owns it, so cancelling FCMA drains the worker first; PAMA next.
  std::unique_ptr<Running> f, p;
  {
    std::lock_guard lock(state_m);
    f = std::move(fcma);
    p = std::move(pama);
    for (auto* r : {f.get(), p.get()})
      if (r && !r->thread->finished()) {
        r->thread->RequestCancel();
        ++cancels_sent;
      }
  }
  if (f) f->thread->Join();  // cooperative: returns when the body returns (the worker is joined inside it)
  if (p) p->thread->Join();
  {
    // NEW (P4a): the ADD worker FCMA handed off (cancel is honoured at its own boundaries: before format, after verify; never inside the publish step)
    std::unique_ptr<NativeAgentThread> a;
    {
      std::lock_guard lock(state_m);
      a = std::move(add_worker);
      if (a && !a->finished()) {
        a->RequestCancel();
        ++cancels_sent;
      }
    }
    if (a) {
      a->Join();
      std::lock_guard lock(state_m);
      ++add_ended;
      ++worker_ended;
    }
  }
  std::lock_guard lock(state_m);
  for (auto* r : {f.get(), p.get()}) {
    if (!r) continue;
    auto rec = r->state->rec;
    if (rec.outcome.empty()) rec.outcome = "cancelled";
    if (r == f.get()) ++fcma_ended;
    else ++pama_ended;
    PushRun(std::move(rec));
  }
  NoteEntry(kEntryFcma, "ended", 0, Now(), "", std::thread::id{}, Uuid{}, Uuid{});
  NoteEntry(kEntryPama, "ended", 0, Now(), "", std::thread::id{}, Uuid{}, Uuid{});
}

void NativeL5Controller::Impl::L5Main() {
  NameAndLowerThisThread("sb-l5");
  {
    std::lock_guard lock(state_m);
    l5_id = std::this_thread::get_id();
    l5_running = true;
    entries[kEntryL5].type_id = kAgentTypeL5;
    entries[kEntryL5].state = "running";
    entries[kEntryL5].thread_id = l5_id;
    entries[kEntryL5].last_start_us = Now();
    ++entries[kEntryL5].starts;
    next_timer_us = Now() + static_cast<std::int64_t>(opts.policy.check_interval_us);
  }
  StartPama(0);  // PAMA's mandatory reconciliation for the filespace: the envelope is installed before any allocation can post
  {
    // SB_NATIVE_WRITE_GATE (SU-1): PAMA's first run could not even start: the gate is decided NOT good now (nothing would ever reap a run), so a
    // waiter (the server's startup) never blocks forever. The gates stay closed.
    bool no_pama = false;
    {
      std::lock_guard lock(state_m);
      if (!pama && !gate_decided) {
        gate_decided = true;
        gate_results.emplace_back(kit->filespace_uuid, "AGENT.PAGE_MANAGER_STARTUP_NOT_GOOD");
        no_pama = true;
      }
    }
    if (no_pama) SignalGateDone();
  }
  for (;;) {
    {
      std::lock_guard lock(wake_m);
      if (stopping) break;
    }
    ReapChildren();
    MonitorDeadlines();
    StartDueWork();
    // sleep until an event (a post, a command, a child's end, a manual-clock advance, stop) or the next deadline
    const std::int64_t next = NextWakeUs();
    std::unique_lock lock(wake_m);
    const auto pred = [&] { return stopping || events != seen; };
    if (clock->manual() || next == std::numeric_limits<std::int64_t>::max()) {
      wake_cv.wait(lock, pred);
    } else {
      const auto delta = next - Now();
      if (delta > 0) wake_cv.wait_for(lock, std::chrono::microseconds(delta), pred);
    }
    seen = events;
  }
  DrainAll();
  SignalGateDone();  // a waiter never outlives L5
  std::lock_guard lock(state_m);
  entries[kEntryL5].state = "ended";
  entries[kEntryL5].last_end_us = Now();
  l5_running = false;
}

// ============================================================================================================================================
// NativeL5Controller
// ============================================================================================================================================
std::unique_ptr<NativeL5Controller> NativeL5Controller::Start(std::shared_ptr<NativeDatabaseLoop> loop, NativeL5Options options, std::string* error) {
  const auto refuse = [&](const char* why) -> std::unique_ptr<NativeL5Controller> {
    if (error) *error = why;
    return nullptr;
  };
  if (!loop || loop->on_loop_thread()) return refuse("loop_unavailable");
  if (options.database_path.empty()) return refuse("database_path_required");
  auto kit = loop->BuildGrowthKit();
  if (!kit) return refuse("growth_kit_unavailable");
  auto self = std::make_unique<NativeL5Controller>();
  self->loop_ = std::move(loop);
  self->kit_ = std::move(kit);
  self->impl_ = std::make_unique<Impl>();
  auto& impl = *self->impl_;
  impl.opts = std::move(options);
  impl.clock = impl.opts.clock ? impl.opts.clock : std::make_shared<RealAgentClock>();
  impl.loop = self->loop_;
  impl.kit = self->kit_;
  impl.agents = self->kit_->agents;  // the facts the engine's authorization projection gave each agent type's principal at open (a copy: the frame decides on it)
#if defined(SB_NATIVE_AGENT_TEST_SEAMS)
  {
    std::function<void(NativeLoopAgentPrincipals&)> adjust;
    {
      std::lock_guard lock(g_seam_mutex);
      adjust = g_agents_adjust;
    }
    if (adjust) adjust(impl.agents);
  }
#endif
  impl.metrics.owner = &impl;
  std::random_device rd;
  impl.seal_key = (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
  impl.entries[kEntryL5].type_id = kAgentTypeL5;
  impl.entries[kEntryFcma].type_id = kAgentTypeFcma;
  impl.entries[kEntryPama].type_id = kAgentTypePama;
  impl.entries[kEntryWorker].type_id = kAgentTypeGrowthWorker;
  for (auto& e : impl.entries) e.state = "created";
  if (const auto id = core::uuid::IssueRuntimeIdentityV7()) impl.entries[kEntryL5].instance_uuid = *id;
  impl.kit->mailbox->SetWakeCallback(&Impl::WakeThunk, &impl);
  if (impl.clock->manual()) impl.clock->SetWake([p = &impl] { p->Wake(); });
  try {
    impl.l5_thread = std::thread([p = &impl] { p->L5Main(); });
  } catch (...) {
    impl.kit->mailbox->ClearWakeCallback();
    return refuse("thread_launch_failed");
  }
  return self;
}

void NativeL5Controller::Stop() {
  if (!impl_) return;
  {
    std::lock_guard lock(impl_->wake_m);
    impl_->stopping = true;
    ++impl_->events;
  }
  impl_->wake_cv.notify_all();
  if (impl_->l5_thread.joinable()) impl_->l5_thread.join();
  if (impl_->stopped) return;
  impl_->stopped = true;
  // The envelope's hooks leave with the frame: nothing posts to a consumer that no longer exists, and nothing calls an observer that is about to be freed.
  impl_->kit->mailbox->ClearWakeCallback();
  impl_->kit->index->ClearFreeCountObserverAndWait();
  impl_->kit->index->SetLowWaterPages(0);
  if (impl_->clock->manual()) impl_->clock->SetWake({});
}

NativeL5Controller::~NativeL5Controller() { Stop(); }

void NativeL5Controller::PostCommand(const NativeAgentCommand& command) {
  if (!impl_) return;
  {
    std::lock_guard lock(impl_->state_m);
    impl_->commands.push_back(command);
  }
  impl_->Wake();
}

std::future<storage::database::FilespaceAddResult> NativeL5Controller::SubmitFilespaceAdd(const FilespaceAddAuthorization& authorization,
                                                                                          const storage::database::FilespaceAddRequest& request) {
  auto task = std::make_shared<NativeFilespaceAddTask>();
  task->authorization = authorization;
  task->request = request;
  auto future = task->done.get_future();
  NativeAgentCommand command;
  command.kind = NativeAgentCommandKind::filespace_add;
  command.request_uuid = request.request_uuid;
  command.add = std::move(task);
  PostCommand(command);  // without a frame (impl_ null) the task dies here: the future reports a broken promise
  return future;
}

void NativeL5Controller::WaitWriteGateDecided() const {
  if (!impl_) return;
  std::unique_lock lock(impl_->gate_m);
  impl_->gate_cv.wait(lock, [&] { return impl_->gate_done; });
}

std::thread::id NativeL5Controller::l5_thread_id() const {
  if (!impl_) return {};
  std::lock_guard lock(impl_->state_m);
  return impl_->l5_id;
}

NativeL5Snapshot NativeL5Controller::Snapshot() const {
  NativeL5Snapshot s;
  if (!impl_) return s;
  auto& i = *impl_;
  std::lock_guard lock(i.state_m);
  s.running = i.l5_running;
  s.l5_thread = i.l5_id;
  s.now_us = i.Now();
  s.next_timer_us = i.next_timer_us;
  s.success_cooldown_until_us = i.success_cooldown_until_us;
  s.refusal_until_us = i.refusal_until_us;
  s.restart_backoff_until_us = i.restart_backoff_until_us;
  s.entries.assign(std::begin(i.entries), std::end(i.entries));
  s.runs = i.runs;
  s.posts_taken = i.posts_taken;
  s.commands_taken = i.commands_taken;
  s.timer_runs = i.timer_runs;
  s.deferred_by_cooldown = i.deferred_by_cooldown;
  s.deferred_by_backoff = i.deferred_by_backoff;
  s.fcma_started = i.fcma_started;
  s.fcma_ended = i.fcma_ended;
  s.worker_started = i.worker_started;
  s.worker_ended = i.worker_ended;
  s.pama_started = i.pama_started;
  s.pama_ended = i.pama_ended;
  s.cancels_sent = i.cancels_sent;
  s.add_started = i.add_started;
  s.add_ended = i.add_ended;
  s.add_running = i.add_worker != nullptr;
  s.write_gate_decided = i.gate_decided;
  s.write_gate_primary_open = i.gate_primary_open;
  s.write_gate_results = i.gate_results;
  s.drain_timeouts = i.drain_timeouts;
  s.restarts = i.restarts;
  s.restart_budget_exhausted = i.restart_budget_exhausted;
  s.quarantined = i.quarantined.load(std::memory_order_acquire);
  s.index_rebuilds = i.index_rebuilds.load(std::memory_order_acquire);
  s.evidence_gaps = i.evidence_gaps;
  s.degraded = i.degraded;
  s.last_evidence_cause = i.last_evidence_cause;
  s.free_pages = i.metrics.free.load(std::memory_order_acquire);
  s.total_pages = i.metrics.total.load(std::memory_order_acquire);
  s.low_water_pages = i.kit->index->low_water_pages();
  s.reserve_pages = i.kit->index->reserve_pages();
  s.metric_stamp_us = i.metrics.stamp_us.load(std::memory_order_acquire);
  s.metric_changes = i.metrics.changes.load(std::memory_order_relaxed);
  return s;
}

}  // namespace scratchbird::server
