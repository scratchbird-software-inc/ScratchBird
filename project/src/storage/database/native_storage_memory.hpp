// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "filespace_bootstrap.hpp"
#include "reservation_backed_memory_resource.hpp"
#include <cstring>
#include <utility>

namespace scratchbird::storage::database {
// A retained actual shared grant, not storage permission or an image allowance.
// The issuing node's manager/ledger must outlive all workspaces and buffers.
// Payload ownership may outlive its workspace; no public release operation can
// free a buffer still owned by a reader. Revocation prevents new allocations,
// but does not invalidate already owned bytes or erase their accounting.
enum class NativeStorageMemoryError {
  none, invalid_binding, invalid_grant, invalid_profile, resource_exhausted
};
struct NativeStorageMemoryBinding {
  core::platform::Uuid database_uuid, operation_uuid, owner_uuid, context_uuid;
};
class NativeStorageMemory;
struct NativeStorageBufferResult;
class NativeStorageBuffer {
 public:
  NativeStorageBuffer() noexcept = default;
  NativeStorageBuffer(const NativeStorageBuffer&)=delete;
  NativeStorageBuffer& operator=(const NativeStorageBuffer&)=delete;
  NativeStorageBuffer(NativeStorageBuffer&& other) noexcept { Swap(other); }
  NativeStorageBuffer& operator=(NativeStorageBuffer&& other) noexcept {
    if(this!=&other){NativeStorageBuffer old(std::move(other));Swap(old);}return *this;
  }
  ~NativeStorageBuffer(){
    // If a shared provider refuses cleanup it retains its allocation record and
    // charge; final owner destruction retries through that same provider.
    Reset();
  }
  core::platform::Status Reset() {
    if(resource_&&data_){
      const auto status=resource_->DeallocateNoAlloc(data_,size_,alignment_);
      if(!status.ok())return status; // Keep the retryable owner and exact bytes.
    }
    data_=nullptr;size_=alignment_=0;resource_.reset();return {};
  }
  core::platform::byte* data() noexcept {return data_;}
  const core::platform::byte* data() const noexcept {return data_;}
  core::platform::usize size() const noexcept {return size_;}
  explicit operator bool() const noexcept {return data_!=nullptr;}
 private:
  void Swap(NativeStorageBuffer& other) noexcept {
    resource_.swap(other.resource_);std::swap(data_,other.data_);
    std::swap(size_,other.size_);std::swap(alignment_,other.alignment_);
  }
  std::shared_ptr<core::memory::ReservationBackedMemoryResource> resource_;
  core::platform::byte* data_=nullptr;
  core::platform::usize size_=0,alignment_=0;
  friend class NativeStorageMemory;
};
struct NativeStorageBufferResult {
  NativeStorageMemoryError error=NativeStorageMemoryError::invalid_grant;
  core::platform::Status allocation_status{core::platform::StatusCode::memory_invalid_request,
    core::platform::Severity::error,core::platform::Subsystem::memory};
  core::platform::DiagnosticRecord diagnostic;
  NativeStorageBuffer buffer;
  bool ok() const noexcept {return error==NativeStorageMemoryError::none&&bool(buffer);}
};
struct NativeStorageMemoryResult;
class NativeStorageArena {
 public:
  NativeStorageArena() noexcept = default;
  NativeStorageArena(const NativeStorageArena&)=delete;
  NativeStorageArena& operator=(const NativeStorageArena&)=delete;
  NativeStorageArena(NativeStorageArena&&) noexcept=default;
  NativeStorageArena& operator=(NativeStorageArena&&) noexcept=default;
  // This is a consumer of the shared allocator, never another governor. Once
  // admitted, only existing backing can be consumed; no callbacks under fences.
  core::memory::AllocationResult Allocate(core::platform::usize bytes,core::platform::usize alignment=0) {
    if(arena_)return arena_->AllocateWithinCapacity(bytes,alignment,0);
    core::memory::AllocationResult out;
    out.status={core::platform::StatusCode::memory_invalid_request,
      core::platform::Severity::error,core::platform::Subsystem::memory};return out;
  }
  core::memory::ArenaCapacitySnapshot Snapshot() const noexcept {
    return arena_?arena_->CapacitySnapshot():core::memory::ArenaCapacitySnapshot{};
  }
  const NativeStorageMemoryBinding& binding() const noexcept {return binding_;}
  explicit operator bool() const noexcept {return bool(arena_);}
 private:
  NativeStorageMemoryBinding binding_;
  std::unique_ptr<core::memory::ArenaAllocator> arena_;
  friend class NativeStorageMemory;
};
struct NativeStorageArenaResult {
  NativeStorageMemoryError error=NativeStorageMemoryError::invalid_grant;
  core::memory::ArenaBackingResult backing{{core::platform::StatusCode::memory_invalid_request,
    core::platform::Severity::error,core::platform::Subsystem::memory}};
  NativeStorageArena arena;
  bool ok() const noexcept {return error==NativeStorageMemoryError::none&&bool(arena);}
};
class NativeStorageMemory {
 public:
  NativeStorageMemory() noexcept = default;
  NativeStorageMemory(const NativeStorageMemory&)=delete;
  NativeStorageMemory& operator=(const NativeStorageMemory&)=delete;
  NativeStorageMemory(NativeStorageMemory&&) noexcept=default;
  NativeStorageMemory& operator=(NativeStorageMemory&&) noexcept=default;
  // Check every ownership dimension at consumption, not only at adoption.
  // An operation UUID does not authorize another initiator/context to spend
  // this retained grant. There is deliberately no partial-binding overload.
  NativeStorageMemoryError CheckBinding(const NativeStorageMemoryBinding& expected) const {
    if(!resource_)return NativeStorageMemoryError::invalid_grant;
    if(binding_.database_uuid!=expected.database_uuid||binding_.operation_uuid!=expected.operation_uuid||
       binding_.owner_uuid!=expected.owner_uuid||binding_.context_uuid!=expected.context_uuid)
      return NativeStorageMemoryError::invalid_binding;
    return resource_->active()?NativeStorageMemoryError::none:NativeStorageMemoryError::invalid_grant;
  }
  bool Matches(const NativeStorageMemoryBinding& expected) const {
    return CheckBinding(expected)==NativeStorageMemoryError::none;
  }
  const NativeStorageMemoryBinding& binding() const noexcept {return binding_;}
  core::memory::ReservationBackedMemoryResourceSnapshot Snapshot() const {
    return resource_?resource_->Snapshot():core::memory::ReservationBackedMemoryResourceSnapshot{};
  }
  // Bind every identity for this new consumer, then allocate real backing
  // before any device fence. The stable owning arena may outlive this workspace.
  NativeStorageArenaResult CreateArena(const NativeStorageMemoryBinding& expected,
      core::platform::usize bytes,core::platform::usize alignment=0) noexcept {
    NativeStorageArenaResult out;
    try {
      out.error=CheckBinding(expected);
      if(out.error!=NativeStorageMemoryError::none)return out;
      auto arena=std::make_unique<core::memory::ArenaAllocator>(resource_);
      out.backing=arena->ReserveBacking(bytes,alignment);
      if(!out.backing.ok()){out.error=NativeStorageMemoryError::resource_exhausted;return out;}
      out.arena.binding_=binding_;out.arena.arena_=std::move(arena);
      out.error=NativeStorageMemoryError::none;return out;
    }catch(const std::bad_alloc&){out.error=NativeStorageMemoryError::resource_exhausted;
      out.backing.status={core::platform::StatusCode::memory_allocation_failed,
        core::platform::Severity::error,core::platform::Subsystem::memory};return out;}
  }
  // NEW (owner 2026-12-01): a buffer for the whole page-zero REGION (2 pages at 4096, one page above), for a reader that decodes page zero.
  // OLD: only AllocatePage existed, one page, which cannot hold a 4096-byte file's page zero.
  NativeStorageBufferResult AllocatePageZeroRegion(const core::platform::Uuid& profile) noexcept {
    return AllocateBytes(profile,true);
  }
  NativeStorageBufferResult AllocatePage(const core::platform::Uuid& profile) noexcept {
    return AllocateBytes(profile,false);
  }
 private:
  NativeStorageBufferResult AllocateBytes(const core::platform::Uuid& profile,bool region) noexcept {
    NativeStorageBufferResult out;
    try {
      const auto* p=disk::FindCanonicalFilespacePageProfile(profile);
      if(!p){out.error=NativeStorageMemoryError::invalid_profile;return out;}
      if(!resource_||!resource_->active())return out;
      const auto bytes=region?disk::FilespacePageZeroRegionBytes(p->page_size_bytes):p->page_size_bytes;
      auto allocated=resource_->Allocate({bytes,p->page_size_bytes,"native storage page buffer"});
      out.allocation_status=allocated.status;out.diagnostic=std::move(allocated.diagnostic);
      if(!allocated.ok()){out.error=NativeStorageMemoryError::resource_exhausted;return out;}
      // No throwing operation may follow physical allocation before ownership.
      out.buffer.resource_=resource_;out.buffer.data_=static_cast<core::platform::byte*>(allocated.pointer);
      out.buffer.size_=allocated.bytes;out.buffer.alignment_=allocated.alignment;
      std::memset(out.buffer.data_,0,out.buffer.size_);
      out.error=NativeStorageMemoryError::none;return out;
    }catch(const std::bad_alloc&){out.error=NativeStorageMemoryError::resource_exhausted;
      out.allocation_status={core::platform::StatusCode::memory_allocation_failed,
        core::platform::Severity::error,core::platform::Subsystem::memory};return out;}
  }
  NativeStorageMemoryBinding binding_;
  std::shared_ptr<core::memory::ReservationBackedMemoryResource> resource_;
  friend NativeStorageMemoryResult AdoptNativeStorageMemory(
    const NativeStorageMemoryBinding&,std::unique_ptr<core::memory::ReservationBackedMemoryResource>&) noexcept;
};
struct NativeStorageMemoryResult {
  NativeStorageMemoryError error=NativeStorageMemoryError::invalid_grant;
  NativeStorageMemory memory;
  bool ok() const noexcept {return error==NativeStorageMemoryError::none;}
};
// Consume exclusive ownership of an already admitted shared grant on success.
// Failure leaves the caller's original grant/payloads intact; never create a governor or
// trusts observations/permission booleans supplied by the scheduling runtime.
inline NativeStorageMemoryResult AdoptNativeStorageMemory(
    const NativeStorageMemoryBinding& binding,
    std::unique_ptr<core::memory::ReservationBackedMemoryResource>& grant) noexcept {
  namespace m=core::memory;
  NativeStorageMemoryResult out;
  for(const auto& id:{binding.database_uuid,binding.operation_uuid,binding.owner_uuid,binding.context_uuid})
    if(!m::MemorySystemUuidValid(id.bytes)){out.error=NativeStorageMemoryError::invalid_binding;return out;}
  try {
    if(!grant)return out;
    const auto& r=grant->request();
    if(!grant->active()||grant->Snapshot().allocated_bytes||!r.operation_id.empty()||
       r.binary_operation_uuid!=binding.operation_uuid.bytes||
       r.binary_ownership[m::MemoryBinaryScopeKind::database]!=binding.database_uuid.bytes||
       r.binary_ownership[m::MemoryBinaryScopeKind::owner]!=binding.owner_uuid.bytes||
       r.binary_ownership[m::MemoryBinaryScopeKind::context]!=binding.context_uuid.bytes||
       r.category!=m::MemoryCategory::page_buffer||
       r.consumer_kind!=m::ReservationBackedMemoryConsumerKind::background_maintenance)return out;
    out.memory.binding_=binding;out.memory.resource_=std::move(grant);
    out.error=NativeStorageMemoryError::none;return out;
  }catch(const std::bad_alloc&){out.error=NativeStorageMemoryError::resource_exhausted;return out;}
}
} // namespace scratchbird::storage::database
