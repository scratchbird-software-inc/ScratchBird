// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "config.hpp"
#include "diagnostics.hpp"
#include "../core/runtime/runtime_crypto_pool_owner.hpp"
#include "../core/catalog/catalog_memory_configuration.hpp"
#include <atomic>
#include <optional>
#include <thread>
#include <array>
#include <map>
#include <mutex>

namespace scratchbird::server {
enum class ProcessCryptoStartError {
  none, already_started, wrong_owner, invalid_policy, identity_failure,
  reservation_failure, pool_failure, diagnostic_seal_failure
};
struct ProcessCryptoStartResult {
  ProcessCryptoStartError error=ProcessCryptoStartError::invalid_policy;
  core::runtime::RuntimeCryptoPoolResult pool{};
  bool ok() const noexcept {return error==ProcessCryptoStartError::none;}
};
enum class NativeBootstrapMemoryKind { storage, database_crypto };
struct NativeBootstrapMemoryRequest {
  core::platform::Uuid database, operation, owner, context;
  std::uint64_t bytes = 0;
  NativeBootstrapMemoryKind kind = NativeBootstrapMemoryKind::storage;
};
enum class NativeBootstrapMemoryError {
  none, wrong_owner, not_ready, busy, invalid_request, reservation_failure,
  allocation_failure, synchronization_failure, child_budget_refused
};
struct NativeBootstrapMemoryResult {
  NativeBootstrapMemoryError error = NativeBootstrapMemoryError::not_ready;
  core::memory::ReservationBackedMemoryResourceAcquireResult admission;
  bool ok() const noexcept { return error == NativeBootstrapMemoryError::none && admission.ok(); }
};
enum class NativeDatabaseMemoryEnvelopeError {
  none, wrong_owner, not_ready, busy, invalid_request, selected_guards_held,
  binding_mismatch, authorization_refused, budget_refused, allocation_failure, synchronization_failure,
  policy_refused, startup_floor_unavailable, page_budget_refused, crypto_budget_refused
};
// Observation of a real ledger constraint, not full memory-policy activation,
// provider admission, a service session, or an engine resource epoch.
struct NativeDatabaseMemoryEnvelopeResult {
  NativeDatabaseMemoryEnvelopeError error=NativeDatabaseMemoryEnvelopeError::invalid_request;
  core::platform::Uuid database, configuration, version;
  std::uint64_t configuration_generation=0, configured_hard_limit_bytes=0, effective_hard_limit_bytes=0;
  std::uint64_t configured_soft_limit_bytes=0, enforced_soft_limit_bytes=0;
  std::uint64_t page_buffer_limit_bytes=0, crypto_limit_bytes=0;
  core::platform::DiagnosticRecord diagnostic;
  bool ok() const noexcept {return error==NativeDatabaseMemoryEnvelopeError::none;}
};
struct NativeDatabaseAllocationBehaviorResult {
  NativeDatabaseMemoryEnvelopeError error=NativeDatabaseMemoryEnvelopeError::not_ready;
  core::memory::DatabaseAllocationBehaviorResult allocation;
  bool ok() const noexcept {return error==NativeDatabaseMemoryEnvelopeError::none&&allocation.ok();}
};
class NativeHostedDatabaseRuntime;
// Exclusive process-host lifetime. Construct before configuration diagnostics;
// Start only after installing the selected actual memory-manager policy, before
// ANY OpenSSL user. Destroy after every hosted worker/provider/engine owner.
// This is not a database grant or an embedded application's global cleanup API.
class ServerProcessCryptoOwner final {
 public:
  ServerProcessCryptoOwner() noexcept;
  // SEARCH_KEY: SB_EMBEDDED_PROCESS_HOST (owner 2026-12-21). An embedded host that holds several native databases open in
  // one process (SBsql) names one delegate per database loop; `max_native_delegates` bounds them (1..kMaxNativeDelegates).
  // The default constructor keeps exactly one, as SBsrv (one database per process) always had.
  static constexpr std::size_t kMaxNativeDelegates=16;
  explicit ServerProcessCryptoOwner(std::size_t max_native_delegates) noexcept;
  ~ServerProcessCryptoOwner();
  ServerProcessCryptoOwner(const ServerProcessCryptoOwner&)=delete;
  ServerProcessCryptoOwner& operator=(const ServerProcessCryptoOwner&)=delete;
  ProcessCryptoStartResult Start(const ServerBootstrapConfig&,
      const core::memory::MemoryPolicyConfigResolveResult&) noexcept;
  // Physical bootstrap backing only. Charge the same actual process ledger
  // and selected manager, additionally scoped to the probed native database.
  // No principal, provider activation, transaction or publication is admitted.
  // The returned resource and every derived owner must retire before this
  // process owner; Close refuses while any such reservation remains live.
  NativeBootstrapMemoryResult AcquireNativeBootstrapResource(NativeBootstrapMemoryRequest) noexcept;
  // SEARCH_KEY: SB_OPEN_STAGE_MODEL (filespace catalog P5a-1; owner 2026-12-12). The native-storage (page_buffer) bytes one more reservation for
  // `database` could be admitted with NOW: the governed memory manager's planning headroom for the page_buffer category (its hard, soft and page-buffer
  // pool limits, live bytes plus reserved-unused credit), and, once the database's envelope is installed, that envelope's page-buffer limit less this
  // ledger's reservations for the database. A planning figure, not a reservation: AcquireNativeBootstrapResource stays the authoritative check.
  // 0 = none, or not readable (wrong thread, policy refuses everything): fail closed. Owner or native-delegate thread. A nil `database` = the process
  // only (the open's first check, before any envelope). Interim until MGMA owns the grant ledger (phasing MGMA-0 / P5a-2).
  std::uint64_t NativeStorageHeadroom(core::platform::Uuid database) const noexcept;
  // Own process-wide OpenSSL algorithm-cache entries in process backing before
  // a database scope first uses local-password primitives. This prepares only
  // library resources; it does not admit or activate a catalog provider.
  core::runtime::RuntimeCryptoPoolResult PrepareNativeLocalPasswordAlgorithms() noexcept;
  // Caller has joined all provider users and released their contexts. Refusal
  // retains backing; never force-free a busy pool merely to unwind.
  core::runtime::RuntimeCryptoPoolResult CloseAfterUserDrain() noexcept;
  core::hash::CryptoMemorySnapshot Snapshot() const noexcept {
    if(!SameOwner()) {
      core::hash::CryptoMemorySnapshot refused;
      refused.observation_error=core::hash::CryptoMemoryError::invalid_binding;
      return refused;
    }
    return pool_.Snapshot();
  }
  bool installed() const noexcept {return SameOwnerOrNativeDelegate()&&installed_;}
  // SEARCH_KEY: SB_PROCESS_CRYPTO_OWNER_NATIVE_DELEGATE (thin-slice S3b). The
  // process owner is affine to the thread that constructed it, but the native
  // hosted runtime is constructed, used and destroyed on ONE engine-owned
  // database-loop thread (SB_NATIVE_DATABASE_LOOP) and calls the native-database
  // entry points of this owner from there. The owner thread names that loop
  // thread as the delegate for those entry points ONLY (the memory-bootstrap,
  // envelope, allocation-behavior, algorithm-preparation and provider-scope
  // calls). Start and CloseAfterUserDrain stay owner-thread-only, and
  // CloseAfterUserDrain refuses while a delegate is set. Only the owner thread
  // may set it, and only one delegate exists; the clear is callable from any
  // thread of this process because the caller guarantees the delegate thread
  // has been joined (nothing else could observe the value).
  // NEW (SB_EMBEDDED_PROCESS_HOST, owner 2026-12-21): up to max_native_delegates
  // delegates exist, one per database loop (1 unless the constructor says more,
  // so SBsrv still has exactly one). The clear names the delegate it ends, so
  // closing one database's loop leaves the others delegated. OLD: one delegate,
  // and the clear took no argument and cleared it.
  bool DelegateNativeDatabaseThread(std::thread::id delegate) noexcept;
  void ClearNativeDatabaseDelegate(std::thread::id delegate) noexcept;
  // The number of delegates set now (observation; the process host refuses its
  // shutdown while any is set).
  std::size_t NativeDelegateCount() const noexcept;
  // SB_EMBEDDED_PROCESS_HOST: true for an owner constructed for more than one database loop (the embedded process host's).
  bool MultiDatabaseHost() const noexcept {return max_native_delegates_>1;}
  // SB_EMBEDDED_PROCESS_HOST (owner 2026-12-21): opener threads. In an embedded host
  // the thread that opens a database is not always the thread that constructed this
  // owner (SBsql's embedded connection runs on its own thread, after a create on the
  // main thread). The process host admits each thread that holds it as an OPENER: an
  // opener may name delegates and may call the native-database entry points, as the
  // owner thread may. Start, CloseAfterUserDrain and Snapshot stay owner-thread-only.
  // Admission is counted per thread and only possible when this owner was constructed
  // for more than one delegate (never for SBsrv's default owner). Any thread of the
  // process may call these; the process host is the only caller.
  bool AdmitOpenerThread(std::thread::id opener) noexcept;
  void RetireOpenerThread(std::thread::id opener) noexcept;
  // Observation of this owner's grant ledger (the process budget and one child budget
  // per open database). Any thread of the process.
  core::memory::HierarchicalMemoryBudgetSnapshot NativeMemoryLedgerSnapshot() const noexcept;
  // The bytes of the process-only reservation this owner made for the process crypto
  // provider (charged to the process budget, no database).
  std::uint64_t ProcessCryptoReservationBytes() const noexcept {return process_crypto_bytes_;}
  // Serialized host work; callback cannot acquire a pool pointer or transfer
  // custody. The actual reservation is checked again by the private owner.
  template<class Work>
    requires std::is_same_v<std::invoke_result_t<Work>,void>
  core::runtime::RuntimeCryptoPoolResult WithProviderScope(Work&& work) {
    if(!SameOwnerOrNativeDelegate())return {core::runtime::RuntimeCryptoPoolError::invalid_binding};
    const auto state=pool_.Snapshot();
    if(state.observation_error!=core::hash::CryptoMemoryError::none)
      return {core::runtime::RuntimeCryptoPoolError::adapter_failure,state.observation_error};
    return pool_.WithMemoryScope(state.binding,std::forward<Work>(work));
  }
 private:
  friend class NativeHostedDatabaseRuntime;
  // Only the retained native host selects these values from its authenticated
  // checkpoint observation, after retiring all selected device guards.
  NativeDatabaseMemoryEnvelopeResult ConstrainNativeDatabaseMemory(
      core::platform::Uuid database, const core::catalog::CatalogMemoryConfiguration&,
      core::platform::Uuid version) noexcept;
  NativeDatabaseMemoryEnvelopeError RetireNativeDatabaseMemory(core::platform::Uuid database) noexcept;
  NativeDatabaseAllocationBehaviorResult InstallNativeDatabaseAllocationBehavior(
      core::platform::Uuid database, const core::catalog::CatalogMemoryConfiguration&,
      core::platform::Uuid version) noexcept;
  bool HasNativeDatabaseAllocationBehavior(core::platform::Uuid database,
      const core::catalog::CatalogMemoryConfiguration&, core::platform::Uuid version) const noexcept;
  bool SameOwner() const noexcept;
  bool SameOwnerOrNativeDelegate() const noexcept;
  const std::uint64_t process_id_;
  const std::thread::id thread_id_;
  // The database-loop threads, or default (no thread) ids. OLD: one atomic slot
  // (native_delegate_). NEW: max_native_delegates_ slots (SB_EMBEDDED_PROCESS_HOST).
  const std::size_t max_native_delegates_=1;
  std::array<std::atomic<std::thread::id>,kMaxNativeDelegates> native_delegates_{};
  // SB_EMBEDDED_PROCESS_HOST: the admission fence below was written for ONE admission
  // owner (the owner thread or the single delegate). With one delegate per database
  // the fence flags and the envelope map are read and written under this mutex; it is
  // recursive so a governor callback re-entering on the same thread still meets the
  // flag and gets `busy`, as before, instead of deadlocking. Another thread waits.
  mutable std::recursive_mutex native_mutex_;
  // SB_EMBEDDED_PROCESS_HOST opener threads (see AdmitOpenerThread), with a count each.
  struct Opener { std::atomic<std::thread::id> thread{}; std::size_t count=0; };
  std::array<Opener,kMaxNativeDelegates> openers_{};
  mutable std::mutex openers_mutex_;
  std::uint64_t process_crypto_bytes_=0;
  std::optional<BootstrapDiagnosticScope> diagnostics_;
  core::memory::HierarchicalMemoryBudgetLedger ledger_;
  core::runtime::RuntimeCryptoPoolOwner pool_;
  core::memory::HierarchicalMemoryScopeRef process_scope_;
  core::memory::HierarchicalMemoryBudgetProvenance provenance_;
  core::memory::HierarchicalMemoryReservationToken process_crypto_token_;
  struct NativeMemoryState {
    NativeDatabaseMemoryEnvelopeResult envelope;
    bool allocation_behavior_installed=false;
  };
  std::map<core::platform::Uuid,NativeMemoryState> native_memory_envelopes_;
  std::uint64_t process_limit_bytes_ = 0;
  bool acquiring_native_ = false;
  bool preparing_native_password_ = false, native_password_algorithms_prepared_ = false;
  bool attempted_=false,installed_=false,provider_cleaned_=false;
};
} // namespace scratchbird::server
