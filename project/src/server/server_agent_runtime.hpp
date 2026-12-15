// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_AGENT_THREAD_RUNTIME

#pragma once

#include "config.hpp"
#include "diagnostics.hpp"
#include "engine_host.hpp"
#include "listener_orchestrator.hpp"
#include "agents/agent_runtime_service_store_api.hpp"
#include "catalog/sys_information_projection.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <exception>
#include <map>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace scratchbird::server {

struct ServerAgentAuthoritySource;
// SEARCH_KEY: SB_NATIVE_AGENT_FRAME (native growth S10): the L5 controlling agent of a natively opened database (native_agent_frame.hpp).
class NativeL5Controller;

enum class ServerAgentActionOutcome {
  kNone,
  kAccepted,
  kRefused,
  kFailed,
};

struct ServerAgentRuntimeWorkerSnapshot {
  std::string name;
  std::string role;
  std::string agent_type_id;
  // SB_AGENT_PRINCIPAL_BINDING_BY_UUID: the committed policy this worker runs
  // and the principal L5 bound its session to. Nil when unbound.
  scratchbird::core::platform::Uuid policy_uuid{};
  scratchbird::core::platform::Uuid principal_uuid{};
  std::string instance_uuid;
  std::string native_thread_id;
  std::uint64_t ticks = 0;
  std::uint64_t actions_accepted = 0;
  std::uint64_t actions_refused = 0;
  std::uint64_t actions_failed = 0;
  std::string last_action;
  std::string last_action_outcome;
  std::string last_diagnostic_code;
  std::string last_diagnostic_detail;
  std::uint64_t last_diagnostic_generation = 0;
};

// A service cleanup result, never the engine's final node-shutdown receipt.
struct ServerAgentRuntimeStopResult {
  bool attempted = false;
  bool durable_cleanup_complete = false;
  std::vector<ServerDiagnostic> diagnostics;
  bool ok() const {
    return diagnostics.empty() && (!attempted || durable_cleanup_complete);
  }
};

struct ServerAgentRuntimeSnapshot {
  bool started = false;
  bool stopping = false;
  std::string startup_agent_state = "not_started";
  std::string shutdown_agent_state = "not_started";
  std::string coordinator_thread_id;
  std::string startup_agent_thread_id;
  std::string shutdown_agent_thread_id;
  ServerAgentRuntimeStopResult stop_result;
  // Retained failure evidence, not the current cleanup disposition. A later
  // successful join does not erase either original exception.
  std::exception_ptr startup_failure;
  std::exception_ptr cleanup_failure;
  enum class CleanupFailureStage { kNone, kSchedulerJoin, kWorkerJoin, kOther };
  CleanupFailureStage cleanup_failure_stage = CleanupFailureStage::kNone;
  std::size_t cleanup_failure_worker_index = 0;
  std::string database_path;
  std::string database_uuid;
  std::string filespace_uuid;
  std::filesystem::path status_path;
  // SEARCH_KEY: SERVER_COORDINATOR_OWNS_MANAGED_LISTENER_START
  // The coordinator starts the node's listeners and retains their startup
  // disposition, so a listener that failed to start is visible to the agent
  // that supervises component startup rather than only to its launcher.
  std::string managed_listener_state = "not_started";
  std::size_t managed_listener_count = 0;
  // SU-1 (A-6, SB_NATIVE_WRITE_GATE): the native coordinator's state ("not_started", or "degraded" while agent types are not built), those types,
  // and whether L5 opened the primary's write gate.
  std::string native_coordinator_state = "not_started";
  std::string native_coordinator_diagnostic_code;  // SB_DIAG_AGENT_COORDINATOR_CHILD_NOT_READY while degraded
  std::vector<std::string> native_children_not_ready;
  bool native_write_gate_primary_open = false;
  std::uint32_t hardware_concurrency = 0;
  std::uint32_t effective_cpu_count = 0;
  std::uint32_t foreground_reserved_capacity = 0;
  std::uint32_t background_worker_slots = 0;
  std::uint32_t worker_thread_count = 0;
  std::string worker_wake_policy;
  std::uint64_t scheduler_ticks = 0;
  std::uint64_t total_worker_ticks = 0;
  std::uint64_t total_actions_accepted = 0;
  std::uint64_t total_actions_refused = 0;
  std::uint64_t total_actions_failed = 0;
  std::uint64_t scheduled_worker_count = 0;
  std::uint64_t min_worker_ticks = 0;
  std::uint64_t max_worker_ticks = 0;
  std::uint64_t starvation_events = 0;
  std::string last_diagnostic_agent_type_id;
  std::string last_diagnostic_action;
  std::string last_diagnostic_outcome;
  std::string last_diagnostic_code;
  std::string last_diagnostic_detail;
  std::uint64_t durable_catalog_generation = 0;
  std::uint64_t durable_lease_count = 0;
  std::uint64_t durable_replay_pending_lease_count = 0;
  std::uint64_t durable_action_backlog_count = 0;
  std::uint64_t durable_replay_pending_action_count = 0;
  std::uint64_t durable_service_evidence_count = 0;
  std::uint64_t last_recovery_replayed_count = 0;
  std::string durable_catalog_root_digest;
  std::uint64_t process_rss_kb = 0;
  std::uint64_t process_rss_high_water_kb = 0;
  std::uint64_t process_vsize_kb = 0;
  bool process_memory_sample_available = false;
  std::vector<ServerAgentRuntimeWorkerSnapshot> workers;
  // SB_AGENT_SELF_ACTION_RIGHTS: agents L5 declined to start, and why.
  struct RefusedAgent {
    std::string agent_type_id;
    scratchbird::core::platform::Uuid policy_uuid{};
    std::string reason;
  };
  std::vector<RefusedAgent> refused_agents;
};

// SEARCH_KEY: SB_AGENT_PRINCIPAL_BINDING_BY_UUID. What L5 bound at start.
struct ServerAgentBinding {
  // Agent type -> committed primary policy UUID, from the policy record itself.
  std::map<std::string, scratchbird::core::platform::Uuid> policy_by_type;
  std::vector<std::string> enabled_types;
  std::map<scratchbird::core::platform::Uuid, InternalStartupSession> sessions;
  std::map<scratchbird::core::platform::Uuid, std::string> refused;
};

class ServerAgentRuntime {
 public:
  ServerAgentRuntime();  // out of line: the native frame member is an incomplete type here
  ServerAgentRuntime(const ServerAgentRuntime&) = delete;
  ServerAgentRuntime& operator=(const ServerAgentRuntime&) = delete;
  ~ServerAgentRuntime();

  // Lifecycle contract: cooperative cancellation only (DR-MGA-RUNTIME-002).
  // Callers must not forcibly cancel/exit a thread inside Start/Stop or terminate
  // owned workers. Request stop, drain, and join before releasing their state.
  // Forced process termination requires recovery; it is not clean shutdown.
  // Thread-launch and post-launch publication failures retain the exception
  // channel after stopping/joining the cohort. This does not certify durable cleanup.
  bool Start(const ServerBootstrapConfig& config,
             const HostedEngineState& engine_state,
             std::vector<ServerDiagnostic>* diagnostics,
             void (*before_failure_cleanup)() noexcept = nullptr);
  // IPC startup owns a coordinator even when no background work is configured.
  // Only committed database declarations may select its workers. A copyable
  // status snapshot cannot substitute for the retained database owner.
  bool StartCoordinator(const ServerBootstrapConfig& config,
                        const HostedEngineState& engine_state,
                        std::vector<ServerDiagnostic>* diagnostics,
                        void (*before_failure_cleanup)() noexcept = nullptr);
  // SEARCH_KEY: SERVER_COORDINATOR_OWNS_MANAGED_LISTENER_START
  // Build and start this node's listener profiles as a coordinator-supervised
  // startup step, recording their disposition in the runtime snapshot. The
  // orchestrator storage stays caller-owned: it is declared ahead of this
  // runtime in the IPC owner so it outlives the coordinator, and the caller
  // keeps the stop paths. Returns the listener operation result unchanged so
  // callers retain their existing refusal handling.
  ServerListenerOperationResult StartManagedListeners(
      const ServerBootstrapConfig& config,
      const ServerLifecycleArtifacts& artifacts,
      ServerListenerOrchestrator* orchestrator);
  // Withdraw new scheduled work while the IPC owner drains its sessions and
  // components. Keep the coordinator and ownership until Stop completes joins.
  void BeginDrain();
  // Start and Stop serialize their complete lifecycle operations. A Stop racing
  // with Start waits through native cohort creation or failure cleanup before
  // it examines/join-cleans that cohort. This does not cancel an in-flight Start.
  // Destruction still requires external lifetime coordination: callers must
  // keep this object alive until all calls return.
  // Return does not constitute a clean durable/node shutdown receipt.
  // Repeated calls retain the same result. Failed durable cleanup requires
  // owning-engine recovery; Start cannot silently discard that failure.
  // Once the completed result is cached, allocation failure during result-copy
  // delivery does not discard its diagnostics; a later Stop can retrieve them.
  // If initial failure reporting itself throws after native joins, failed cleanup
  // is still cached, possibly without diagnostics. The exception propagates;
  // repeated Stop does not repeat durable operations and Start remains refused.
  ServerAgentRuntimeStopResult Stop();
  ServerAgentRuntimeSnapshot Snapshot() const;

 private:
  bool StartImpl(const ServerBootstrapConfig& config,
                 const HostedEngineState& engine_state,
                 std::vector<ServerDiagnostic>* diagnostics,
                 void (*before_failure_cleanup)() noexcept,
                 bool database_configured);
  // Caller holds lifecycle_mutex_; used by Start's native-failure unwind too.
  ServerAgentRuntimeStopResult StopWithLifecycleLock();
  bool InitializeConfiguredAgents(const ServerBootstrapConfig& config,
                                  std::vector<ServerDiagnostic>* diagnostics);
  ServerAgentRuntimeStopResult CompleteDurableShutdown();
  // The native frame: L5 (a thread) and, through it, FCMA / PAMA / the growth worker. Started by StartImpl for a natively opened database, stopped (cooperatively,
  // every thread joined) by Stop BEFORE the database loop can close. Null for a legacy database. OLD: "and for an embedded open". NEW (owner
  // 2026-12-14, SB_EMBEDDED_RUNS_SERVER_STARTUP): the SBsql embedded client starts it like SBsrv; an embedded open whose embedder never calls Start has none.
  std::unique_ptr<NativeL5Controller> native_l5_;
  std::string native_coordinator_state_ = "not_started";
  std::string native_coordinator_diagnostic_code_;
  std::vector<std::string> native_children_not_ready_;
  bool native_write_gate_primary_open_ = false;
  struct WorkerEvidence {
    std::string name;
    std::string role;
    std::string agent_type_id;
    scratchbird::core::platform::Uuid policy_uuid{};
    scratchbird::core::platform::Uuid principal_uuid{};
    std::string instance_uuid;
    std::string lease_uuid;
    std::string lease_owner_uuid;
    std::string native_thread_id;
    bool durable_lease_acquired = false;
    std::uint64_t last_lease_heartbeat_generation = 0;
    std::uint64_t ticks = 0;
    std::uint64_t actions_accepted = 0;
    std::uint64_t actions_refused = 0;
    std::uint64_t actions_failed = 0;
    std::string last_action;
    std::string last_action_outcome;
    std::string last_diagnostic_code;
    std::string last_diagnostic_detail;
    std::uint64_t last_diagnostic_generation = 0;
  };

  void SchedulerLoop();
  void WorkerLoop(std::size_t worker_index);
  void RunWorkerTick(std::size_t worker_index, std::uint64_t generation);
  void RecordWorkerTick(std::size_t worker_index,
                        std::uint64_t generation,
                        std::string last_action,
                        ServerAgentActionOutcome action_outcome,
                        std::string diagnostic_code,
                        std::string diagnostic_detail);
  void UpdateRuntimeCatalogSnapshotLocked(
      const scratchbird::core::agents::DurableAgentCatalogImage& catalog);
  bool IsPrimaryWorkerForAgent(std::size_t worker_index,
                               const std::string& agent_type_id) const;
  void WriteStatusSnapshot() const;
  std::string StatusJson() const;

  // Acquired by external Start/Stop callers before all other runtime locks.
  // Workers never acquire it: the lifecycle owner holds it while joining them.
  std::mutex lifecycle_mutex_;
  mutable std::mutex state_mutex_;
  mutable std::mutex file_mutex_;
  std::mutex schedule_mutex_;
  std::condition_variable schedule_cv_;
  bool started_ = false;
  bool durable_service_started_ = false;
  bool coordinator_mode_ = false;
  bool coordinator_startup_complete_ = false;
  // Protected by schedule_mutex_. A failed native join leaves the coordinator
  // waiting with its database owner retained until a later Stop retries it.
  bool coordinator_children_joined_ = false;
  std::exception_ptr coordinator_shutdown_failure_;
  std::string startup_agent_state_ = "not_started";
  std::string shutdown_agent_state_ = "not_started";
  std::string startup_agent_thread_id_;
  std::string shutdown_agent_thread_id_;
  std::optional<DatabaseOwnershipLock::CoordinatorLease> coordinator_lease_;
  ServerAgentRuntimeStopResult last_stop_result_;
  std::exception_ptr startup_failure_;
  std::exception_ptr cleanup_failure_;
  ServerAgentRuntimeSnapshot::CleanupFailureStage cleanup_failure_stage_ =
      ServerAgentRuntimeSnapshot::CleanupFailureStage::kNone;
  std::size_t cleanup_failure_worker_index_ = 0;
  std::atomic_bool stopping_{false};
  std::string database_path_;
  std::string database_uuid_;
  // The authenticated internal startup session this coordinator consumes.
  //
  // SEARCH_KEY: SECURITY-INTERNAL-SESSION-ADMISSION
  // Copied from HostedDatabaseRuntime only after the ownership check succeeds,
  // so it can never be populated from a copied status record -- which is what
  // server_agent_authority_admission_* asserts across its four fabricated
  // modes. Absent means the database committed no internal authority, and the
  // engine must still refuse BEGIN; the coordinator does not synthesize one.
  InternalStartupSession internal_startup_session_;
  // The committed security state loaded once at start (binding, start checks
  // and L5's startup transactions). Held only while Start runs.
  std::shared_ptr<const ServerAgentAuthoritySource> start_authority_;
  // One session per agent type, bound by L5 to that type's committed principal.
  //
  // SEARCH_KEY: SECURITY-AGENT-SESSION-BINDING
  // Owner decision D18 (option 3, 2026-10-30): agent principals carry no
  // credential; L5 binding a session to the committed principal UUID is the
  // only way to act as an agent. Bound in Start from the same retained-owner
  // branch as internal_startup_session_, so a copied status record still yields
  // nothing. A type without exactly one committed principal has no entry, and
  // its worker refuses rather than falling back to the internal session.
  // Written before workers launch; read under state_mutex_.
  // Keyed by committed policy UUID (SB_AGENT_PRINCIPAL_BINDING_BY_UUID).
  std::map<scratchbird::core::platform::Uuid, InternalStartupSession> agent_sessions_;
  std::map<std::string, scratchbird::core::platform::Uuid> agent_policy_by_type_;
  std::vector<ServerAgentRuntimeSnapshot::RefusedAgent> refused_agents_;
  std::string filespace_uuid_;
  std::filesystem::path status_path_;
  std::string managed_listener_state_ = "not_started";
  std::size_t managed_listener_count_ = 0;
  std::uint32_t hardware_concurrency_ = 0;
  std::uint32_t effective_cpu_count_ = 0;
  std::uint32_t foreground_reserved_capacity_ = 0;
  std::uint32_t background_worker_slots_ = 0;
  std::string worker_wake_policy_;
  std::uint64_t scheduled_generation_ = 0;
  std::uint64_t scheduler_ticks_ = 0;
  std::vector<std::uint64_t> worker_completed_generations_;
  std::string scheduler_thread_id_;
  std::vector<std::string> selected_agents_;
  std::vector<std::string> server_agent_runtime_test_options_;
  std::vector<WorkerEvidence> worker_evidence_;
  mutable std::mutex database_transaction_mutex_;
  mutable std::mutex runtime_service_mutex_;
  scratchbird::engine::internal_api::AgentRuntimeServiceStore runtime_service_;
  std::uint64_t durable_catalog_generation_ = 0;
  std::uint64_t durable_lease_count_ = 0;
  std::uint64_t durable_replay_pending_lease_count_ = 0;
  std::uint64_t durable_action_backlog_count_ = 0;
  std::uint64_t durable_replay_pending_action_count_ = 0;
  std::uint64_t durable_service_evidence_count_ = 0;
  std::uint64_t last_recovery_replayed_count_ = 0;
  std::string durable_catalog_root_digest_;
  std::thread scheduler_thread_;
  std::vector<std::thread> worker_threads_;
};

scratchbird::engine::internal_api::SysInformationIparAgentLifecycleSource
BuildIparAgentLifecycleProjectionSource(const ServerAgentRuntimeSnapshot& snapshot);

}  // namespace scratchbird::server
