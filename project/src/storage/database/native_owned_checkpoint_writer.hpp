// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "native_owned_checkpoint_source.hpp"
#include "careful_write.hpp"
#include <algorithm>
#include <span>
#include <thread>

namespace scratchbird::storage::database {
enum class NativeWriterError {
  none,invalid_request,invalid_operation,wrong_process,withdrawn,busy,read_handle_live,
  source_failure,resource_exhausted,filespace_absent,profile_mismatch,invalid_buffer,
  extent_invalid,extent_outside_file,read_only_member,io_failure,synchronization_failure,close_failure
};
// Bounded-I/O primitive observations; fixed-root reads retain their separate
// complete source diagnostics. Neither a sync nor successful bytes certify MGA,
// authorization, a recovery decision, an installed graph or durable publication.
struct NativeWriterPhysicalEffects {
  u64 read_attempts=0,read_bytes=0,write_attempts=0,write_bytes=0;
  u64 size_attempts=0,sync_attempts=0,successful_syncs=0;
  // NEW (growth S1): reservation calls issued by ExtendTo and the bytes they covered (counted when the call reached the device).
  u64 extend_attempts=0,extend_bytes=0;
  bool uncertain_write=false,counts_saturated=false;
  bool operator==(const NativeWriterPhysicalEffects&)const=default;
};
struct NativeWriterIoResult {
  NativeWriterError error=NativeWriterError::invalid_operation;
  Uuid operation_uuid,filespace_uuid;
  disk::BoundedIoError extent_error=disk::BoundedIoError::none;
  std::optional<disk::BoundedIoResult> size_observation,io;
  int synchronization_native_error=0;
  NativeWriterPhysicalEffects effects;
  bool ok()const noexcept{return error==NativeWriterError::none&&io&&io->ok();}
};
struct NativeOwnedWriterResult;
enum class NativeWriterHandleCloseDisposition {not_present,released,retained,released_after_error,indeterminate_quarantined};
struct NativeWriterHandleCloseReceipt {
  NativeWriterHandleCloseDisposition disposition=NativeWriterHandleCloseDisposition::not_present;
  u32 native_error=0;bool attempted=false;
};
struct NativeWriterMemberCloseReceipt {
  Uuid filespace_uuid,page_size_profile_uuid;
  std::optional<disk::BoundedIoResult> synchronization;
  NativeWriterHandleCloseReceipt data,ownership;
};
struct NativeWriterCloseResult {
  NativeWriterError error=NativeWriterError::invalid_request;
  std::size_t member_count=0;
  // Adopted cohort FileDevice handles only, NOT the retained original route
  // owner/OS node locks, which remain held until this actual owner retires.
  // This is not a complete node-shutdown or durable publication receipt.
  bool all_members_retired=false,historical_close_uncertainty=false;
  Uuid first_uncertain_filespace;
  u32 first_uncertain_native_error=0;
  int synchronization_native_error=0;
  bool ok()const noexcept{return error==NativeWriterError::none&&all_members_retired&&!historical_close_uncertainty;}
};
class NativeOwnedCheckpointWriter final {
  struct OperationState;
  struct FixedRootReaderState;
 public:
  class FixedRootReadLease;
  class FixedRootObservation;
  class OperationContinuity;
  class Operation;
  struct OperationResult;
  NativeOwnedCheckpointWriter(const NativeOwnedCheckpointWriter&)=delete;
  NativeOwnedCheckpointWriter& operator=(const NativeOwnedCheckpointWriter&)=delete;
  // Initial physical custody only. Consumes supplied members and persistent
  // grant ONLY on success; never upgrades an existing read source. No admitted
  // principal/configuration/provider/session/recovery/BEGIN authority results.
  static NativeOwnedWriterResult AdoptRouteWithMemory(
      const std::shared_ptr<disk::RouteSourceTransition>&,const Uuid&,const Uuid&,
      std::vector<std::unique_ptr<disk::FileDevice>>&,NativeOwnedCheckpointMemoryLimits,
      NativeStorageMemory&,const NativeStorageMemoryBinding&,
      NativeStorageMemory&,const NativeStorageMemoryBinding&) noexcept;
  // Nonblocking reservation, not a held mutex. Linearized actual ownership
  // survives read Reset; no control/registry lock spans callbacks/I/O.
  static OperationResult TryBeginOperation(std::shared_ptr<NativeOwnedCheckpointWriter>,
      const Uuid& operation_uuid) noexcept;
  // Preallocated exact member output, no implicit drain wait. Capacity is
  // validated before withdrawal/effects. Busy withdraws NEW admission while
  // accepted operations retain responsibility. Retry resynchronizes only
  // retained members; uncertain retired native handles are NEVER retried.
  static NativeWriterCloseResult Close(std::shared_ptr<NativeOwnedCheckpointWriter>,
      std::span<NativeWriterMemberCloseReceipt>) noexcept;
  void Withdraw()noexcept{accepting_.store(false,std::memory_order_release);}
  // SEARCH_KEY: SB_FILESPACE_ADD_COHORT_DECLARATION (filespace catalog P4a, plan hazard (a)). Every fixed-root read of a serving open re-reads the
  // directory and judges it against cohort_policy_ (CompleteFixedRootCohort, records == devices + unsupplied). A slot written into the serving root
  // (ADD FILESPACE) adds a record no device supplies, so the SAME operation that writes the slot declares the member unsupplied (it is not opened in
  // this session: offline admission at the next open), and the operation that clears its own slot undeclares it. Only the holder of the live
  // operation may edit (Operation::EditUnsuppliedMember): every fixed-root read needs that same reservation, so no read sees the slot without the
  // declaration or the declaration without the slot. Refused: a member a device supplies or declared twice (duplicate), undeclaring one not
  // declared (absent), a reader live on the operation (busy).
  enum class CohortDeclareError:std::uint8_t{none,busy,duplicate,absent,invalid_request,resource_exhausted};
  // SEARCH_KEY: SB_FILESPACE_LIVE_ADMISSION (filespace catalog P4b; owner 2026-12-11 "P4b"). A member the ADD declared unsupplied is SUPPLIED to the serving
  // cohort in the same process. Three steps under ONE live operation (the ADD's publish step): Stage (fallible: the device opened on THIS thread, its bootstrap
  // inspected, the N+1 tables built in the block tail, the candidate completeness policy) -> ReadStagedFixedRootWithMemory (a fixed-root lease over the
  // CANDIDATE table, judged by the candidate policy: reads only) -> PublishStaged (noexcept, after the commit: the table spans and the policy change together).
  // Nothing of the cohort is visible before Publish; a StagedMember dropped unpublished closes its device (flock released) and rewinds its tail bytes.
  // Every reader copies the device table at lease acquisition and every operation is exclusive and loop-thread affine, so no reader sees a torn table.
  enum class CohortSupplyError:std::uint8_t{none,invalid_request,busy,not_declared,duplicate,capacity,bootstrap_mismatch,not_adoptable,resource_exhausted};
  class StagedMember;
  const Uuid& database_uuid()const noexcept{return cohort_->database_;}
  const Uuid& primary_uuid()const noexcept{return cohort_->primary_;}
  // Reporting-only cumulative loss counters, never storage/admission evidence.
  // Fixed observations are safe even when an optional metrics allocation fails.
  u64 failed_io_latency_observations()const noexcept {
    if(!InOwningProcess())return 0;
    u64 total=0;for(const auto& member:cohort_->memory_state_->devices){
      const auto n=member.device->failed_io_latency_observations();
      if(n>UINT64_MAX-total)return UINT64_MAX;total+=n;
    }return total;
  }

  // SB_NATIVE_FIXED_ROOT_READ: the operation reservation, read through page
  // zero's fixed roots (the selected-checkpoint reader went with that layer,
  // W4d). One reader may be live per operation; I/O waits for it to retire.
  class FixedRootReadLease final {
   public:
    FixedRootReadLease()noexcept=default;
    FixedRootReadLease(const FixedRootReadLease&)=delete;FixedRootReadLease& operator=(const FixedRootReadLease&)=delete;
    FixedRootReadLease(FixedRootReadLease&& other)noexcept{other.CheckAccess();state_=std::move(other.state_);}
    FixedRootReadLease& operator=(FixedRootReadLease&& other)noexcept{if(this!=&other){other.CheckAccess();Reset();state_=std::move(other.state_);}return *this;}
    ~FixedRootReadLease(){Reset();}
    explicit operator bool()const noexcept{CheckAccess();return bool(state_);}
    const NativeFixedRootMemoryLease& source()const noexcept;
    const Uuid& operation_uuid()const noexcept;
    void Reset()noexcept;
   private:
    friend class NativeOwnedCheckpointWriter;friend class Operation;
    void CheckAccess()const noexcept;
    std::unique_ptr<FixedRootReaderState> state_;
  };
  struct FixedRootReadResult:NativeOwnedSourceDiagnostics {
    NativeWriterError writer_error=NativeWriterError::invalid_operation;
    FixedRootReadLease lease;
    bool ok()const noexcept{return writer_error==NativeWriterError::none&&error==NativeOwnedSourceError::none&&bool(lease);}
  };
  // The fixed-root images after the device guards retire, so the same
  // operation can perform bounded I/O while they are consulted. No reader can
  // be run on it: only the retained images are exposed.
  class FixedRootObservation final {
   public:
    FixedRootObservation() noexcept=default;
    FixedRootObservation(const FixedRootObservation&)=delete;
    FixedRootObservation& operator=(const FixedRootObservation&)=delete;
    FixedRootObservation(FixedRootObservation&& other) noexcept {
      other.CheckAccess();custody_=std::move(other.custody_);state_=std::move(other.state_);
    }
    FixedRootObservation& operator=(FixedRootObservation&& other) noexcept {
      if(this!=&other){other.CheckAccess();Reset();custody_=std::move(other.custody_);state_=std::move(other.state_);}return *this;
    }
    ~FixedRootObservation(){Reset();}
    explicit operator bool() const noexcept {CheckAccess();return bool(state_);}
    const NativeFixedRootIdentity& identity() const noexcept {return Lease().identity();}
    std::span<const disk::FilespaceRootReference> roots() const noexcept {return Lease().roots();}
    const disk::FilespaceRootReference* Root(u16 kind) const noexcept {return Lease().Root(kind);}
    const NativeReadTransactionInventory& inventory() const noexcept {return Lease().inventory();}
    std::span<const NativeInventoryPageBinding> inventory_pages() const noexcept {return Lease().inventory_pages();}
    const NativeReadAllocationChain& allocation() const noexcept {return Lease().allocation();}
    const NativeReadDirectoryChain& directory() const noexcept {return Lease().directory();}
    const Uuid& operation_uuid() const noexcept;
    void Reset() noexcept;
   private:
    friend class NativeOwnedCheckpointWriter;
    friend class Operation;
    void CheckAccess() const noexcept;
    const NativeFixedRootMemoryLease& Lease() const noexcept;
    std::shared_ptr<void> custody_;
    std::unique_ptr<FixedRootReaderState> state_;
  };
  struct FixedRootObservationResult:NativeOwnedSourceDiagnostics {
    NativeWriterError writer_error=NativeWriterError::invalid_operation;
    FixedRootObservation observation;
    bool ok() const noexcept {
      return writer_error==NativeWriterError::none&&error==NativeOwnedSourceError::none&&bool(observation);
    }
  };
  // Exact reservation lifetime, not a copy of its descriptive UUID. A retained
  // pin prevents Reset/reacquire (even using the same UUID) from replacing the
  // operation between an inspected preimage and its physical publication.
  class OperationContinuity final {
   public:
    OperationContinuity()noexcept=default;
    OperationContinuity(const OperationContinuity&)=delete;
    OperationContinuity& operator=(const OperationContinuity&)=delete;
    OperationContinuity(OperationContinuity&& other)noexcept {
      other.Check();state_=std::move(other.state_);custody_=std::move(other.custody_);
    }
    OperationContinuity& operator=(OperationContinuity&& other)noexcept {
      other.Check();Check();if(this!=&other){state_=std::move(other.state_);custody_=std::move(other.custody_);}return *this;
    }
    ~OperationContinuity(){Check();state_.reset();custody_.reset();}
    explicit operator bool()const noexcept{Check();return bool(state_);}
   private:
    friend class Operation;
    void Check()const noexcept;
    std::shared_ptr<OperationState> state_;
    // Enclosing host supplies its actual full-custody owner. It is lifetime
    // retention only; callers cannot use this to manufacture a writer state.
    std::shared_ptr<void> custody_;
  };
  class Operation final {
   public:
    Operation()noexcept=default;
    Operation(const Operation&)=delete;Operation& operator=(const Operation&)=delete;
    Operation(Operation&& other)noexcept{if(other.state_&&other.Check()!=NativeWriterError::none)std::terminate();state_=std::move(other.state_);}
    Operation& operator=(Operation&& other)noexcept{if(this!=&other){if(other.state_&&other.Check()!=NativeWriterError::none)std::terminate();Reset();state_=std::move(other.state_);}return *this;}
    ~Operation(){Reset();}
    explicit operator bool()const noexcept{return Check()==NativeWriterError::none;}
    void Reset()noexcept;
    const Uuid& identity()const noexcept;
    const NativeWriterPhysicalEffects& effects()const noexcept;
    OperationContinuity RetainContinuity(std::shared_ptr<void> custody={})const noexcept {
      OperationContinuity pin;if(Check()!=NativeWriterError::none)return pin;
      pin.state_=state_;pin.custody_=std::move(custody);return pin;
    }
    bool HasContinuity(const OperationContinuity& pin)const noexcept {
      pin.Check();return Check()==NativeWriterError::none&&state_==pin.state_;
    }
    FixedRootReadResult ReadFixedRootWithMemory(NativeFixedRootMemoryLimits,NativeStorageMemory&,
        const NativeStorageMemoryBinding&) noexcept;
    FixedRootObservationResult ObserveFixedRootWithMemory(NativeFixedRootMemoryLimits,NativeStorageMemory&,
        const NativeStorageMemoryBinding&,std::shared_ptr<void> custody={}) noexcept;
    // Exclusive buffers remain caller-owned. No extension, page allocation,
    // journal, implicit repair or new attempt identity. A failed call can have
    // effects: retain this operation and the original owning journal request.
    NativeWriterIoResult ReadAtBounded(const Uuid&,const Uuid& expected_profile,u64,std::span<byte>) noexcept;
    NativeWriterIoResult WriteAtBounded(const Uuid&,const Uuid& expected_profile,u64,std::span<const byte>) noexcept;
    NativeWriterIoResult Sync(const Uuid&,const Uuid& expected_profile) noexcept;
    // NEW (growth S1, SB_CAREFUL_WRITE_EXTEND): make the filespace's file `new_size_bytes` long with a physical reservation. The same
    // refusals as a write before any I/O (read_handle_live, busy, filespace_absent, profile_mismatch, read_only_member, ...), one typed
    // CarefulExtendError per cause; never shrinks. This operation is thread-affine (the loop's): the management thread needs its own
    // capability (design-addendum-threading.md section 5, owner question 1). The file may become LONGER than page zero declares (design
    // Q1 = R2: page zero is the only commit).
    struct ExtendResult {NativeWriterError error=NativeWriterError::invalid_operation;
      disk::CarefulExtendResult extend;NativeWriterPhysicalEffects effects;
      bool ok()const noexcept{return error==NativeWriterError::none&&extend.ok();}};
    ExtendResult ExtendTo(const Uuid&,const Uuid& expected_profile,u64 new_size_bytes,
        disk::CarefulExtendReservation reservation=disk::CarefulExtendReservation::require_native) noexcept;
    // SB_FILESPACE_ADD_COHORT_DECLARATION: declare (add) / undeclare a member the serving cohort does not supply, under THIS live operation.
    CohortDeclareError EditUnsuppliedMember(const Uuid& member,bool add)noexcept;
    // SB_FILESPACE_LIVE_ADMISSION (P4b): see StagedMember.
    // The device moves into `out` only on success; a refused device stays with the caller (it is closed on the thread that opened it).
    CohortSupplyError StageSuppliedMember(std::unique_ptr<disk::FileDevice>& device,const Uuid& database,StagedMember& out)noexcept;
    FixedRootReadResult ReadStagedFixedRootWithMemory(const StagedMember&,NativeFixedRootMemoryLimits,NativeStorageMemory&,
        const NativeStorageMemoryBinding&)noexcept;
    bool PublishStaged(StagedMember&)noexcept;
   private:
    friend class NativeOwnedCheckpointWriter;
    friend class OperationContinuity;
    NativeWriterError Check()const noexcept;
    std::shared_ptr<OperationState> state_;
  };
  struct OperationResult {
    NativeWriterError error=NativeWriterError::invalid_request;
    disk::RouteSourceTransitionError route_error=disk::RouteSourceTransitionError::none;
    Operation operation;
    bool ok()const noexcept{return error==NativeWriterError::none&&bool(operation);}
  };
 private:
  NativeOwnedCheckpointWriter()=default;
  bool InOwningProcess()const noexcept{return cohort_&&cohort_->InOwningProcess();}
  struct OperationState {
    std::shared_ptr<NativeOwnedCheckpointWriter> owner;
    Uuid identity;
    std::thread::id thread=std::this_thread::get_id();
    NativeWriterPhysicalEffects effects;
    bool registered=false,reader_live=false,io_active=false;
    ~OperationState(){if(registered&&owner->InOwningProcess()){
      if(thread!=std::this_thread::get_id()||reader_live||io_active)std::terminate();
      owner->busy_.store(false,std::memory_order_release);}}
  };
  struct FixedRootReaderState {
    std::shared_ptr<OperationState> operation;
    NativeFixedRootMemoryHandle fixed;
    bool owns_read_reservation=true;
    ~FixedRootReaderState(){fixed.Reset();if(operation&&owns_read_reservation)operation->reader_live=false;}
  };
  static FixedRootReadResult ReadFixedRootOver(Operation&,std::span<const disk::NativeFilespaceDevice>,const NativeOwnedCohortPolicy&,
      NativeFixedRootMemoryLimits,NativeStorageMemory&,const NativeStorageMemoryBinding&)noexcept;
  static void RetireObservationGuards(FixedRootObservation& observation) noexcept {
    auto& state=*observation.state_;
    state.fixed.ReleaseDeviceGuards();
    state.owns_read_reservation=false;state.operation->reader_live=false;
  }
  static NativeWriterIoResult Io(Operation&,disk::BoundedIoOperation,const Uuid&,const Uuid&,u64,
      std::span<byte>,std::span<const byte>) noexcept;
  std::shared_ptr<disk::RouteSourceTransition> transition_;
  // Never returned through the legacy mutable-device read facade.
  std::shared_ptr<NativeOwnedCheckpointSource> cohort_;
  std::atomic<bool> accepting_{true},busy_{false};
  // Called only through Operation::EditUnsuppliedMember (the live reservation is the exclusion).
  CohortDeclareError EditUnsuppliedLocked(const Uuid& member,bool add)noexcept{
    using E=CohortDeclareError;
    if(!cohort_||!core::uuid::IsEngineIdentityUuid(member))return E::invalid_request;
    try{
      auto& policy=cohort_->cohort_policy_;
      std::vector<Uuid> next;if(policy.unsupplied)next=*policy.unsupplied;
      const auto at=std::find(next.begin(),next.end(),member);
      if(add){
        if(at!=next.end())return E::duplicate;
        for(const auto& d:cohort_->memory_state_->devices)if(d.filespace_uuid==member)return E::duplicate;
        next.push_back(member);
      }else{
        if(at==next.end())return E::absent;
        next.erase(at);
      }
      policy.unsupplied=next.empty()?nullptr:std::make_shared<const std::vector<Uuid>>(std::move(next));
      return E::none;
    }catch(...){return E::resource_exhausted;}
  }
  // Q283 = yes (owner 2026-11-19): set by any write this writer attempts (a failed attempt too:
  // its effect is unknown). Close syncs a writable member only when it is set. (Was: Close always
  // synchronised, so shutting down an unwritten open cost one fsync of the data file.)
  std::atomic<bool> dirty_{false};
  bool close_uncertain_=false;
  Uuid first_uncertain_filespace_;
  u32 first_uncertain_native_error_=0;
};
// SB_FILESPACE_LIVE_ADMISSION (P4b): the staged N+1 cohort. Loop thread only (the operation's thread); owns the new device until it is published.
class NativeOwnedCheckpointWriter::StagedMember final {
 public:
  StagedMember()noexcept=default;
  StagedMember(const StagedMember&)=delete;StagedMember& operator=(const StagedMember&)=delete;
  ~StagedMember(){Drop();}
  explicit operator bool()const noexcept{return bool(device_);}
  const Uuid& member()const noexcept{return member_;}
  std::span<const disk::NativeFilespaceDevice> candidate()const noexcept{return devices_;}
  // Unpublished: release the device (its flock) and rewind the tail if this table is still the last allocation.
  void Drop()noexcept{
    if(device_){
      if(device_->route_owner_storage_guard_.owns_lock())device_->route_owner_storage_guard_.unlock();
      device_.reset();
    }
    if(state_&&state_->tail_used==mark_+bytes_)state_->tail_used=mark_;
    state_=nullptr;owned_={};devices_={};unsupplied_.reset();supplied_.reset();
  }
 private:
  friend class NativeOwnedCheckpointWriter;friend class Operation;
  std::unique_ptr<disk::FileDevice> device_;
  NativeOwnedCheckpointMemoryState* state_=nullptr;
  std::size_t mark_=0,bytes_=0;
  std::span<std::unique_ptr<disk::FileDevice>> owned_;
  std::span<disk::NativeFilespaceDevice> devices_;
  NativeOwnedCohortPolicy policy_;
  std::shared_ptr<const std::vector<Uuid>> unsupplied_,supplied_;
  Uuid member_;
};
inline void NativeOwnedCheckpointWriter::OperationContinuity::Check()const noexcept {
  if(state_&&(!state_->owner->InOwningProcess()||state_->thread!=std::this_thread::get_id()))std::terminate();
}
struct NativeOwnedWriterResult:NativeOwnedSourceDiagnostics {
  std::shared_ptr<NativeOwnedCheckpointWriter> writer;
  bool ok()const noexcept{return error==NativeOwnedSourceError::none&&writer!=nullptr;}
};
inline NativeOwnedWriterResult NativeOwnedCheckpointWriter::AdoptRouteWithMemory(
    const std::shared_ptr<disk::RouteSourceTransition>& transition,const Uuid& database,const Uuid& primary,
    std::vector<std::unique_ptr<disk::FileDevice>>& secondary,NativeOwnedCheckpointMemoryLimits limits,
    NativeStorageMemory& persistent,const NativeStorageMemoryBinding& persistent_binding,
    NativeStorageMemory& transient,const NativeStorageMemoryBinding& transient_binding)noexcept {
  NativeOwnedWriterResult out;
  try{
    if(!transition)return out;
    // Reject inherited registry state before any wrapper allocation/callback.
    if(transition->ObserveDrain().state==disk::RouteSourceDrainState::wrong_process){
      out.error=NativeOwnedSourceError::route_admission;out.route_error=disk::RouteSourceTransitionError::wrong_process;return out;}
    // All wrapper allocation precedes the existing atomic cohort-consumption.
    auto writer=std::shared_ptr<NativeOwnedCheckpointWriter>(new NativeOwnedCheckpointWriter);
    writer->transition_=transition;
    auto adopted=NativeOwnedCheckpointSource::AdoptRouteWithMemoryImpl(transition,database,primary,secondary,
        limits,persistent,persistent_binding,transient,transient_binding,disk::RouteSourceAdmissionKind::initial_writer);
    static_cast<NativeOwnedSourceDiagnostics&>(out)=std::move(static_cast<NativeOwnedSourceDiagnostics&>(adopted));
    if(!adopted.ok())return out;
    writer->cohort_=std::move(adopted.owner);out.writer=std::move(writer);return out;
  }catch(const std::bad_alloc&){out.error=NativeOwnedSourceError::resource_exhausted;}
   catch(const std::system_error&){out.error=NativeOwnedSourceError::lock_failure;}
  return out;
}
inline NativeOwnedCheckpointWriter::CohortDeclareError NativeOwnedCheckpointWriter::Operation::EditUnsuppliedMember(
    const Uuid& member,bool add)noexcept{
  if(Check()!=NativeWriterError::none)return CohortDeclareError::invalid_request;
  if(state_->reader_live||state_->io_active)return CohortDeclareError::busy;
  return state_->owner->EditUnsuppliedLocked(member,add);
}
inline NativeOwnedCheckpointWriter::CohortSupplyError NativeOwnedCheckpointWriter::Operation::StageSuppliedMember(
    std::unique_ptr<disk::FileDevice>& device,const Uuid& database,StagedMember& out)noexcept{
  using E=CohortSupplyError;
  out.Drop();
  if(Check()!=NativeWriterError::none||!device)return E::invalid_request;
  if(state_->reader_live||state_->io_active)return E::busy;
  auto& owner=*state_->owner;
  if(!owner.cohort_||!owner.cohort_->memory_state_)return E::invalid_request;
  auto& cohort=*owner.cohort_;auto& ms=*cohort.memory_state_;
  if(database!=cohort.database_)return E::invalid_request;
  if(!device->CanAdoptIndependentSource())return E::not_adoptable;  // opened on THIS thread with its own exclusive flock and guard
  try{
    NativeOwnedSourceDiagnostics diagnostics;disk::NativeFilespaceDevice member{};
    if(!NativeOwnedCheckpointSource::InspectMemoryBootstrap(*device,database,member,diagnostics))return E::bootstrap_mismatch;
    const auto& policy=cohort.cohort_policy_;
    if(!policy.unsupplied||std::find(policy.unsupplied->begin(),policy.unsupplied->end(),member.filespace_uuid)==policy.unsupplied->end())
      return E::not_declared;
    for(const auto& d:ms.devices)if(d.filespace_uuid==member.filespace_uuid||d.device==device.get())return E::duplicate;
    const std::size_t n=ms.devices.size()+1;
    using P=std::unique_ptr<disk::FileDevice>;
    const auto bump=[&](std::size_t bytes,std::size_t align)->void*{
      void* at=ms.tail.data()+ms.tail_used;std::size_t room=ms.tail.size()-ms.tail_used;
      if(!std::align(align,bytes,at,room))return nullptr;
      ms.tail_used=static_cast<std::size_t>(static_cast<byte*>(at)-ms.tail.data())+bytes;return at;};
    const std::size_t mark=ms.tail_used;
    auto* pointers=static_cast<P*>(bump(n*sizeof(P),alignof(P)));
    auto* table=pointers?static_cast<disk::NativeFilespaceDevice*>(bump(n*sizeof(disk::NativeFilespaceDevice),alignof(disk::NativeFilespaceDevice))):nullptr;
    if(!table){ms.tail_used=mark;return E::capacity;}
    std::uninitialized_value_construct_n(pointers,n);
    std::uninitialized_value_construct_n(table,n);
    for(std::size_t i=0;i+1<n;++i)table[i]=ms.devices[i];
    table[n-1]=member;
    std::vector<Uuid> unsupplied=*policy.unsupplied;unsupplied.erase(std::find(unsupplied.begin(),unsupplied.end(),member.filespace_uuid));
    std::vector<Uuid> supplied;if(policy.supplied_secondary)supplied=*policy.supplied_secondary;supplied.push_back(member.filespace_uuid);
    out.unsupplied_=unsupplied.empty()?nullptr:std::make_shared<const std::vector<Uuid>>(std::move(unsupplied));
    out.supplied_=std::make_shared<const std::vector<Uuid>>(std::move(supplied));
    out.policy_=policy;out.policy_.unsupplied=out.unsupplied_;out.policy_.supplied_secondary=out.supplied_;
    out.state_=&ms;out.mark_=mark;out.bytes_=ms.tail_used-mark;
    out.owned_={pointers,n};out.devices_={table,n};out.member_=member.filespace_uuid;
    table[n-1].device=device.get();
    out.device_=std::move(device);
    return E::none;
  }catch(...){out.Drop();return E::resource_exhausted;}
}
inline bool NativeOwnedCheckpointWriter::Operation::PublishStaged(StagedMember& staged)noexcept{
  if(Check()!=NativeWriterError::none||state_->reader_live||state_->io_active||!staged.device_)return false;
  auto& cohort=*state_->owner->cohort_;auto& ms=*cohort.memory_state_;
  if(staged.state_!=&ms||staged.owned_.size()!=ms.devices.size()+1)return false;
  // No fallible work below: move the owners, hand the new device's guard over exactly as the adoption does, publish the spans and the policy together.
  for(std::size_t i=0;i<ms.owned.size();++i)staged.owned_[i]=std::move(ms.owned[i]);
  staged.device_->route_owner_storage_guard_.unlock();
  staged.owned_[staged.owned_.size()-1]=std::move(staged.device_);
  ms.owned=staged.owned_;ms.devices=staged.devices_;
  cohort.cohort_policy_.unsupplied=std::move(staged.unsupplied_);
  cohort.cohort_policy_.supplied_secondary=std::move(staged.supplied_);
  staged.state_=nullptr;staged.owned_={};staged.devices_={};
  return true;
}
inline NativeOwnedCheckpointWriter::OperationResult NativeOwnedCheckpointWriter::TryBeginOperation(
    std::shared_ptr<NativeOwnedCheckpointWriter> owner,const Uuid& identity)noexcept {
  OperationResult out;using E=NativeWriterError;
  if(!owner||!core::uuid::IsEngineIdentityUuid(identity))return out;
  if(!owner->InOwningProcess()){out.error=E::wrong_process;return out;}
  if(!owner->accepting_.load(std::memory_order_acquire)){out.error=E::withdrawn;return out;}
  // A reentrant attempt while this thread owns a read device guard
  // must refuse BEFORE allocating another control object. CAS below still
  // provides the actual admission linearization under competing callers.
  if(owner->busy_.load(std::memory_order_acquire)){out.error=E::busy;return out;}
  try{
    auto state=std::make_shared<OperationState>();state->owner=owner;state->identity=identity;
    bool idle=false;if(!owner->busy_.compare_exchange_strong(idle,true,std::memory_order_acq_rel)){
      out.error=E::busy;return out;}
    state->registered=true;
    out.route_error=owner->transition_->CheckTransferredWriterAdmission();
    if(out.route_error!=disk::RouteSourceTransitionError::none){
      out.error=out.route_error==disk::RouteSourceTransitionError::wrong_process?E::wrong_process:E::withdrawn;return out;}
    if(!owner->accepting_.load(std::memory_order_acquire)){out.error=E::withdrawn;return out;}
    out.operation.state_=std::move(state);out.error=E::none;
  }catch(const std::bad_alloc&){out.error=E::resource_exhausted;}
  return out;
}
inline NativeWriterCloseResult NativeOwnedCheckpointWriter::Close(std::shared_ptr<NativeOwnedCheckpointWriter> owner,
    std::span<NativeWriterMemberCloseReceipt> receipts)noexcept {
  NativeWriterCloseResult out;
  if(!owner)return out;
  if(!owner->InOwningProcess()){out.error=NativeWriterError::wrong_process;return out;}
  const auto& devices=owner->cohort_->memory_state_->devices;
  if(receipts.size()<devices.size()||!receipts.data()||
      receipts.size()>std::numeric_limits<std::size_t>::max()/sizeof(NativeWriterMemberCloseReceipt)||
      reinterpret_cast<std::uintptr_t>(receipts.data())>std::numeric_limits<std::uintptr_t>::max()-receipts.size_bytes())return out;
  owner->accepting_.store(false,std::memory_order_release);
  bool idle=false;if(!owner->busy_.compare_exchange_strong(idle,true,std::memory_order_acq_rel)){
    out.error=NativeWriterError::busy;return out;}
  struct Reservation {NativeOwnedCheckpointWriter& owner;~Reservation(){owner.busy_.store(false,std::memory_order_release);}} reservation{*owner};
  out.error=NativeWriterError::none;out.member_count=devices.size();out.all_members_retired=true;
  const auto remember=[&](const Uuid& filespace,u32 error){if(!owner->close_uncertain_){
    owner->close_uncertain_=true;owner->first_uncertain_filespace_=filespace;owner->first_uncertain_native_error_=error;}};
  for(std::size_t n=0;n<devices.size();++n){auto& receipt=receipts[n];receipt={};const auto& member=devices[n];
    receipt.filespace_uuid=member.filespace_uuid;receipt.page_size_profile_uuid=member.page_size_profile_uuid;
    try{
      if(member.device->is_open()&&!member.device->read_only()&&owner->dirty_.load(std::memory_order_acquire)){
        disk::FileDevice::BoundedIoBatch batch(*member.device);receipt.synchronization=batch.Sync();
        if(!receipt.synchronization->ok()){
          out.error=NativeWriterError::io_failure;out.all_members_retired=false;continue;}
      }
      const auto closed=member.device->CloseNativeWriterWithoutSync();
      const auto copy=[](const disk::FileDevice::NativeWriterHandleClose& native){NativeWriterHandleCloseReceipt r;
        using D=disk::FileDevice::NativeWriterCloseDisposition;using W=NativeWriterHandleCloseDisposition;
        switch(native.disposition){case D::not_present:r.disposition=W::not_present;break;
          case D::released:r.disposition=W::released;break;case D::retained:r.disposition=W::retained;break;
          case D::released_after_error:r.disposition=W::released_after_error;break;
          case D::indeterminate_quarantined:r.disposition=W::indeterminate_quarantined;break;}
        r.native_error=native.native_error;r.attempted=native.attempted;return r;};
      receipt.data=copy(closed.data);receipt.ownership=copy(closed.ownership);
      for(const auto& handle:{receipt.data,receipt.ownership}){
        if(handle.disposition==NativeWriterHandleCloseDisposition::retained)out.all_members_retired=false;
        if(handle.native_error){
          if(handle.disposition!=NativeWriterHandleCloseDisposition::retained)remember(member.filespace_uuid,handle.native_error);
          out.error=NativeWriterError::close_failure;}
      }
    }catch(const std::system_error& e){out.error=NativeWriterError::synchronization_failure;
      out.synchronization_native_error=e.code().value();out.all_members_retired=false;}
  }
  out.historical_close_uncertainty=owner->close_uncertain_;out.first_uncertain_filespace=owner->first_uncertain_filespace_;
  out.first_uncertain_native_error=owner->first_uncertain_native_error_;
  if(out.historical_close_uncertainty&&out.error==NativeWriterError::none)out.error=NativeWriterError::close_failure;
  return out;
}
inline NativeWriterError NativeOwnedCheckpointWriter::Operation::Check()const noexcept {
  if(!state_)return NativeWriterError::invalid_operation;
  if(!state_->owner->InOwningProcess())return NativeWriterError::wrong_process;
  if(state_->thread!=std::this_thread::get_id())std::terminate();
  return NativeWriterError::none;
}
inline void NativeOwnedCheckpointWriter::Operation::Reset()noexcept {
  if(state_&&state_->owner->InOwningProcess()&&state_->thread!=std::this_thread::get_id())std::terminate();
  state_.reset(); // A live restricted reader retains the same reservation.
}
inline const Uuid& NativeOwnedCheckpointWriter::Operation::identity()const noexcept {
  if(Check()!=NativeWriterError::none)std::terminate();return state_->identity;
}
inline const NativeWriterPhysicalEffects& NativeOwnedCheckpointWriter::Operation::effects()const noexcept {
  if(Check()!=NativeWriterError::none)std::terminate();return state_->effects;
}
inline void NativeOwnedCheckpointWriter::FixedRootReadLease::CheckAccess()const noexcept {
  if(state_&&(!state_->operation->owner->InOwningProcess()||state_->operation->thread!=std::this_thread::get_id()))std::terminate();
}
inline const NativeFixedRootMemoryLease& NativeOwnedCheckpointWriter::FixedRootReadLease::source()const noexcept {
  CheckAccess();if(!state_)std::terminate();return *state_->fixed;
}
inline const Uuid& NativeOwnedCheckpointWriter::FixedRootReadLease::operation_uuid()const noexcept {
  CheckAccess();if(!state_)std::terminate();return state_->operation->identity;
}
inline void NativeOwnedCheckpointWriter::FixedRootReadLease::Reset()noexcept {
  if(!state_)return;
  if(!state_->operation->owner->InOwningProcess()){
    // Same child-only close/abandon rule as the qualified native read owner.
    state_->operation.reset();(void)state_.release();return;
  }
  CheckAccess();state_.reset();
}
inline void NativeOwnedCheckpointWriter::FixedRootObservation::CheckAccess() const noexcept {
  if(state_&&(!state_->operation->owner->InOwningProcess()||state_->operation->thread!=std::this_thread::get_id()))std::terminate();
}
inline const NativeFixedRootMemoryLease& NativeOwnedCheckpointWriter::FixedRootObservation::Lease() const noexcept {
  CheckAccess();if(!state_)std::terminate();return *state_->fixed;
}
inline const Uuid& NativeOwnedCheckpointWriter::FixedRootObservation::operation_uuid() const noexcept {
  CheckAccess();if(!state_)std::terminate();return state_->operation->identity;
}
inline void NativeOwnedCheckpointWriter::FixedRootObservation::Reset() noexcept {
  CheckAccess();state_.reset();custody_.reset();
}
inline NativeOwnedCheckpointWriter::FixedRootObservationResult NativeOwnedCheckpointWriter::Operation::ObserveFixedRootWithMemory(
    NativeFixedRootMemoryLimits limits,NativeStorageMemory& memory,
    const NativeStorageMemoryBinding& binding,std::shared_ptr<void> custody) noexcept {
  FixedRootObservationResult out;
  auto read=ReadFixedRootWithMemory(limits,memory,binding);
  static_cast<NativeOwnedSourceDiagnostics&>(out)=std::move(static_cast<NativeOwnedSourceDiagnostics&>(read));
  out.writer_error=read.writer_error;
  if(!read.ok())return out;
  out.observation.custody_=std::move(custody);
  out.observation.state_=std::move(read.lease.state_);
  RetireObservationGuards(out.observation);
  return out;
}
inline NativeOwnedCheckpointWriter::FixedRootReadResult NativeOwnedCheckpointWriter::Operation::ReadFixedRootWithMemory(
    NativeFixedRootMemoryLimits limits,NativeStorageMemory& memory,const NativeStorageMemoryBinding& binding)noexcept {
  FixedRootReadResult early;early.writer_error=Check();if(early.writer_error!=NativeWriterError::none)return early;
  const auto& cohort=*state_->owner->cohort_;
  return ReadFixedRootOver(*this,cohort.memory_state_->devices,cohort.cohort_policy_,limits,memory,binding);
}
// SB_FILESPACE_LIVE_ADMISSION (P4b): the same read over the STAGED candidate table, judged by the candidate policy. Nothing is published by it.
inline NativeOwnedCheckpointWriter::FixedRootReadResult NativeOwnedCheckpointWriter::Operation::ReadStagedFixedRootWithMemory(
    const StagedMember& staged,NativeFixedRootMemoryLimits limits,NativeStorageMemory& memory,const NativeStorageMemoryBinding& binding)noexcept {
  FixedRootReadResult out;out.writer_error=Check();if(out.writer_error!=NativeWriterError::none)return out;
  if(!staged.device_||staged.state_!=state_->owner->cohort_->memory_state_.get()){out.writer_error=NativeWriterError::invalid_request;return out;}
  return ReadFixedRootOver(*this,staged.devices_,staged.policy_,limits,memory,binding);
}
inline NativeOwnedCheckpointWriter::FixedRootReadResult NativeOwnedCheckpointWriter::ReadFixedRootOver(Operation& operation,
    std::span<const disk::NativeFilespaceDevice> table,const NativeOwnedCohortPolicy& policy,
    NativeFixedRootMemoryLimits limits,NativeStorageMemory& memory,const NativeStorageMemoryBinding& binding)noexcept {
  FixedRootReadResult out;out.writer_error=operation.Check();if(out.writer_error!=NativeWriterError::none)return out;
  auto& state_=operation.state_;
  // Retain the operation before any allocation or
  // callback, and hand the live flag to the reader state before any fallible
  // work, so it is cleared exactly once.
  const auto retained=state_;
  if(retained->reader_live){out.writer_error=NativeWriterError::read_handle_live;return out;}
  if(retained->io_active){out.writer_error=NativeWriterError::busy;return out;}
  try{
    const auto& cohort=*retained->owner->cohort_;
    if(!limits.maximum_backing_bytes||!limits.maximum_verification_image_bytes){out.writer_error=NativeWriterError::invalid_request;return out;}
    retained->reader_live=true;
    struct ReadReservation {OperationState& state;bool transferred=false;
      ~ReadReservation(){if(!transferred)state.reader_live=false;}} reservation{*retained};
    auto reader=std::make_unique<FixedRootReaderState>();reader->operation=retained;
    reservation.transferred=true;
    out.memory_error=cohort.memory_state_->memory.CheckBinding(cohort.memory_state_->memory.binding());
    if(out.memory_error!=NativeStorageMemoryError::none){out.error=NativeOwnedSourceError::memory_failure;out.writer_error=NativeWriterError::source_failure;return out;}
    auto fixed=AcquireNativeFixedRootMemoryLease(cohort.database_,table,cohort.primary_,limits,memory,binding);
    out.FromFixedRootSource(fixed);
    if(!fixed.ok()){out.writer_error=NativeWriterError::source_failure;return out;}
    if(!NativeOwnedCheckpointSource::CompleteFixedRootCohort(*fixed.lease,table,policy)){
      out.error=NativeOwnedSourceError::incomplete_cohort;out.writer_error=NativeWriterError::source_failure;return out;}
    reader->fixed=std::move(fixed.lease);out.lease.state_=std::move(reader);
    out.error=NativeOwnedSourceError::none;out.writer_error=NativeWriterError::none;
  }catch(const std::bad_alloc&){out.error=NativeOwnedSourceError::resource_exhausted;out.writer_error=NativeWriterError::resource_exhausted;}
   catch(const std::system_error&){out.error=NativeOwnedSourceError::lock_failure;out.writer_error=NativeWriterError::synchronization_failure;}
  return out;
}
inline NativeWriterIoResult NativeOwnedCheckpointWriter::Io(Operation& operation,disk::BoundedIoOperation kind,
    const Uuid& filespace,const Uuid& profile,u64 offset,std::span<byte> output,std::span<const byte> input)noexcept {
  using E=NativeWriterError;NativeWriterIoResult out;out.error=operation.Check();out.filespace_uuid=filespace;
  if(out.error!=E::none)return out;
  // Batch destruction publishes optional observations. A reentrant callback
  // may reset the public Operation, but must not retire this call's devices or
  // invalidate IoUse's final io_active reset.
  const auto retained=operation.state_;
  auto& state=*retained;out.operation_uuid=state.identity;out.effects=state.effects;
  const auto fail=[&](E e){out.error=e;out.effects=state.effects;return out;};
  if(state.reader_live)return fail(E::read_handle_live);
  if(state.io_active)return fail(E::busy);
  const auto& devices=state.owner->cohort_->memory_state_->devices;
  const auto found=std::find_if(devices.begin(),devices.end(),[&](const auto& d){return d.filespace_uuid==filespace;});
  if(found==devices.end())return fail(E::filespace_absent);
  if(found->page_size_profile_uuid!=profile)return fail(E::profile_mismatch);
  // Secondary/archive handles retain their actual immutable per-member OS
  // capability. Owning a writable primary never upgrades any other member.
  if(kind!=disk::BoundedIoOperation::read&&found->device->read_only())return fail(E::read_only_member);
  const auto count=kind==disk::BoundedIoOperation::read?output.size():input.size();
  const auto* pointer=kind==disk::BoundedIoOperation::read?static_cast<const void*>(output.data()):static_cast<const void*>(input.data());
  if(count&&(!pointer||reinterpret_cast<std::uintptr_t>(pointer)>std::numeric_limits<std::uintptr_t>::max()-count))return fail(E::invalid_buffer);
  if(kind!=disk::BoundedIoOperation::sync){out.extent_error=disk::CheckFileDeviceExtentNative(offset,count);
    if(out.extent_error!=disk::BoundedIoError::none)return fail(E::extent_invalid);}
  struct IoUse {OperationState& state;explicit IoUse(OperationState& s):state(s){state.io_active=true;}~IoUse(){state.io_active=false;}} use{state};
  const auto add=[&](u64& target,u64 n){if(n>std::numeric_limits<u64>::max()-target){target=UINT64_MAX;state.effects.counts_saturated=true;}else target+=n;};
  try{
    // Batch owns fixed receipts. Its internal operation guard is released
    // before its destructor publishes any allocating observation/callback.
    disk::FileDevice::BoundedIoBatch batch(*found->device);
    if(kind==disk::BoundedIoOperation::write){
      // Marked before the attempt: a write that fails part-way still needs the close-time sync.
      state.owner->dirty_.store(true,std::memory_order_release);
      out.size_observation=batch.Size();if(out.size_observation->native_attempted)add(state.effects.size_attempts,1);
      if(!out.size_observation->ok())return fail(E::io_failure);
      if(offset>out.size_observation->size_bytes||count>out.size_observation->size_bytes-offset)return fail(E::extent_outside_file);
      out.io=batch.WriteAt(offset,input.data(),count);
      if(out.io->native_attempted){add(state.effects.write_attempts,1);add(state.effects.write_bytes,out.io->bytes_transferred);
        if(!out.io->ok())state.effects.uncertain_write=true;}
    }else if(kind==disk::BoundedIoOperation::read){out.io=batch.ReadAt(offset,output.data(),count);
      if(out.io->native_attempted){add(state.effects.read_attempts,1);add(state.effects.read_bytes,out.io->bytes_transferred);}
    }else {out.io=batch.Sync();if(out.io->native_attempted)add(state.effects.sync_attempts,1);
      if(out.io->synchronized)add(state.effects.successful_syncs,1);}
    return fail(out.io->ok()?E::none:E::io_failure);
  }catch(const std::system_error& e){out.synchronization_native_error=e.code().value();return fail(E::synchronization_failure);}
}
inline NativeOwnedCheckpointWriter::Operation::ExtendResult NativeOwnedCheckpointWriter::Operation::ExtendTo(const Uuid& f,const Uuid& p,
    u64 new_size,disk::CarefulExtendReservation reservation)noexcept {
  using E=NativeWriterError;using X=disk::CarefulExtendError;ExtendResult out;out.error=Check();
  const auto refuse=[&](E e,X x){out.error=e;out.extend.error=x;if(state_)out.effects=state_->effects;return out;};
  if(out.error!=E::none)return refuse(out.error,out.error==E::wrong_process?X::writer_wrong_process:out.error==E::withdrawn?X::writer_withdrawn:X::writer_invalid_operation);
  const auto retained=state_;auto& state=*retained;
  if(state.reader_live)return refuse(E::read_handle_live,X::writer_read_handle_live);
  if(state.io_active)return refuse(E::busy,X::writer_busy);
  const auto& devices=state.owner->cohort_->memory_state_->devices;
  const auto found=std::find_if(devices.begin(),devices.end(),[&](const auto& d){return d.filespace_uuid==f;});
  if(found==devices.end())return refuse(E::filespace_absent,X::writer_filespace_absent);
  if(found->page_size_profile_uuid!=p)return refuse(E::profile_mismatch,X::writer_profile_mismatch);
  if(found->device->read_only())return refuse(E::read_only_member,X::writer_read_only_member);
  struct IoUse {OperationState& state;explicit IoUse(OperationState& s):state(s){state.io_active=true;}~IoUse(){state.io_active=false;}} use{state};
  const auto add=[&](u64& target,u64 n){if(n>std::numeric_limits<u64>::max()-target){target=UINT64_MAX;state.effects.counts_saturated=true;}else target+=n;};
  // Marked before the attempt: a reservation that fails part-way may still have changed the file, so Close syncs.
  state.owner->dirty_.store(true,std::memory_order_release);
  out.extend=disk::ExtendFileDeviceTo(*found->device,new_size,reservation);
  if(out.extend.native_reservation_attempted){add(state.effects.extend_attempts,1);
    if(out.extend.size_after>out.extend.size_before)add(state.effects.extend_bytes,out.extend.size_after-out.extend.size_before);}
  out.effects=state.effects;out.error=E::none;
  return out;
}
inline NativeWriterIoResult NativeOwnedCheckpointWriter::Operation::ReadAtBounded(const Uuid& f,const Uuid& p,u64 at,std::span<byte> output)noexcept {
  return Io(*this,disk::BoundedIoOperation::read,f,p,at,output,{});
}
inline NativeWriterIoResult NativeOwnedCheckpointWriter::Operation::WriteAtBounded(const Uuid& f,const Uuid& p,u64 at,std::span<const byte> input)noexcept {
  return Io(*this,disk::BoundedIoOperation::write,f,p,at,{},input);
}
inline NativeWriterIoResult NativeOwnedCheckpointWriter::Operation::Sync(const Uuid& f,const Uuid& p)noexcept {
  return Io(*this,disk::BoundedIoOperation::sync,f,p,0,{},{});
}
} // namespace scratchbird::storage::database
