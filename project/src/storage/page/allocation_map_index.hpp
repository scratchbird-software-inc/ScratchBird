// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "allocation_map_writer.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_ALLOCATION_MAP_INDEX (native file growth, step S3; design 2027-01-20-native-growth-design/design.md 2.4 and
// 2027-01-22-growth-s1-s3/design-addendum-threading.md).
//
// The in-memory index of ONE filespace's allocation-map chain: per map page {page, generation, first page, slots, free slots inside
// page zero's total}, the filespace's total_pages and the free-page count. It is a CACHE: the file is authoritative (the map STATE
// nibbles of the slots inside page zero's total), the index is re-derived by Build and verified against the file by every allocation
// (the one map page it reads). Page zero's free_pages field is a non-authoritative hint (owner Q5); this count is not that field.
//
// WHY (OLD vs NEW): OLD, every allocation re-read and re-decoded the WHOLE chain (O(file) I/O and heap per allocation, unusable once
// growth makes chains long). NEW, an allocation reads ONE map page. Memory is bounded by the number of map pages (about 56 bytes
// each), not by the page images.
//
// THREADING (the owner's principle 2026-12-03: management work never runs on a user's worker thread and never makes user work wait):
//   - Allocation (user/system, any thread) is SHORT: under the one allocation mutex it picks the lowest map with a free slot, reads that
//     ONE page, issues its record and state writes (plus the syncs the barrier policy demands) and updates the counts. It never extends
//     the file, never reserves space and never waits for growth. When no page is available above the reserve it returns the refusal at
//     once and POSTS a growth request through the GrowthRequestSink (a non-blocking interface; none is installed in this step).
//   - Growth (the management thread) does its heavy work (reserve, write new map pages into UNPUBLISHED space, sync) without ever
//     touching the index, then calls PublishGrowth after the page-zero commit: a short in-memory step under the same mutex.
//   - Counts (total_pages, free_count) are atomics, readable by any thread without the mutex; they are exact as of the last release of it.
//   - The FreeCountObserver and the GrowthRequestSink are called OUTSIDE the mutex.
// The index is built lazily by the first allocation if Build was not called (once; a failed build leaves it unbuilt).

// What a refused allocation tells the growth agent (the message the page manager would post; no agent exists in this step).
// NEW (growth S4, owner decision 5): why the post was made. allocation_refused = a user (or system) allocation found no usable page (design T2);
// reserve_used = a SYSTEM-owned allocation (a chain-growth allocation: transaction/session chain, evidence) SUCCEEDED but left free <= the reserve,
// so the reserve is being spent and the growth must come before the next system allocation needs it. Both are urgent.
// NEW (growth S9, owner decision 5, 2026-12-04): low_water = the PAMA allocation envelope's O(1) check after an allocation found (free + released) at or below
// the low-water mark (policy DATA): the spec's capacity_extend notification. It is posted ONCE per crossing (a latch re-armed when a growth lifts free above the mark
// or by SetLowWaterPages) on the URGENT lane (owner: capacity_extend from PAMA is urgent).
enum class GrowthReason : std::uint8_t { allocation_refused, reserve_used, low_water };
struct GrowthRequest {
  u64 total_pages = 0;
  u64 free_pages = 0;
  u64 reserve_pages = 0;
  bool urgent = true;  // an allocation was refused (design T2) or the reserve was used; a low-water post (T1) is not produced by this step
  GrowthReason reason = GrowthReason::allocation_refused;
};
class GrowthRequestSink {
 public:
  virtual ~GrowthRequestSink() = default;
  // Must not block, must not allocate unboundedly, must not call back into the index.
  virtual void PostGrowthRequest(const GrowthRequest&) noexcept = 0;
};
class FreeCountObserver {
 public:
  virtual ~FreeCountObserver() = default;
  // The metric producer hook (sb_page_free_count). Must not block or call back into the index.
  virtual void FreeCountChanged(u64 free_pages, u64 total_pages) noexcept = 0;
};

// A map page appended by a growth operation, as the publisher reports it. Slot 0 of an appended map is the map's own record, so
// `allocated_live` is at least 1; every other live slot is free.
struct AppendedMap {
  u64 page = 0, generation = 0, first_page = 0;
  u32 slots = 0;
  u32 allocated_live = 1;
};
struct AllocationIndexMap {
  u64 page = 0, generation = 0, first_page = 0;
  u32 slots = 0;
  u64 free = 0;  // free slots inside total_pages
};

class AllocationMapIndex {
 public:
  AllocationMapIndex() = default;
  AllocationMapIndex(const AllocationMapIndex&) = delete;
  AllocationMapIndex& operator=(const AllocationMapIndex&) = delete;

  // One pass over the chain (no image retained). Idempotent while built. Any thread; takes the allocation mutex.
  AllocationWriteError Build(scratchbird::storage::disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept;
  bool built() const noexcept { return built_.load(std::memory_order_acquire); }
  // Drops the cache (re-Build re-derives it from the file).
  void Reset() noexcept;

  // Lock-free reads (exact as of the last release of the allocation mutex).
  u64 total_pages() const noexcept { return total_.load(std::memory_order_acquire); }
  u64 free_count() const noexcept { return free_.load(std::memory_order_acquire); }
  u64 map_count() const noexcept { return maps_count_.load(std::memory_order_acquire); }
  // The EFFECTIVE reserve: the policy's value, never below the floor (durable writers P2: the audit chain's reserve rule, floor 8 pages). Every consumer
  // (allocation refusal, the growth request, the agents' decisions) reads this; every setter passes through the floor.
  u64 reserve_pages() const noexcept {
    const u64 policy = reserve_.load(std::memory_order_acquire), floor = reserve_floor_.load(std::memory_order_acquire);
    return policy > floor ? policy : floor;
  }
  // NEW (durable writers P2): the reserve floor; set once at open when an audit chain is bound (8 pages). Raising it never lowers a larger policy reserve.
  void SetReserveFloorPages(u64 pages) noexcept { reserve_floor_.store(pages, std::memory_order_release); }
  u64 reserve_floor_pages() const noexcept { return reserve_floor_.load(std::memory_order_acquire); }
  // Policy input (design 4.3 #9, provisional): user-owned allocations are refused when free <= reserve. Default 0.
  void SetReservePages(u64 pages) noexcept { reserve_.store(pages, std::memory_order_release); }
  // NEW (growth S9): the PAMA envelope's low-water mark (policy input, provisional; 0 = off). Setting it re-arms the once-per-crossing latch.
  void SetLowWaterPages(u64 pages) noexcept {
    low_water_.store(pages, std::memory_order_release);
    low_water_posted_.store(false, std::memory_order_release);
  }
  u64 low_water_pages() const noexcept { return low_water_.load(std::memory_order_acquire); }
  // NEW (growth S9, owner decision 10): drop the cache and re-derive it from the file as ONE step under the allocation mutex, so no allocation can run the
  // lazy build in the gap between a Reset and a Build (the quarantine's Reset+Build). Refuses (index left dropped, built() false) when the chain does not read.
  AllocationWriteError Rebuild(scratchbird::storage::disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept;
  // Install before use; not owned; the pointee must outlive the index. Null removes.
  void SetGrowthRequestSink(GrowthRequestSink* sink) noexcept { sink_.store(sink, std::memory_order_release); }
  void SetFreeCountObserver(FreeCountObserver* observer) noexcept { observer_.store(observer, std::memory_order_release); }
  // NEW (growth S10): removes the observer AND waits until no call into it is in flight (an allocation thread inside Notify / PublishGrowth), so the owner may free it
  // at once. Never call it from the observer itself.
  void ClearFreeCountObserverAndWait() noexcept {
    observer_.store(nullptr, std::memory_order_release);
    while (observer_inflight_.load(std::memory_order_acquire) != 0) std::this_thread::yield();
  }
  std::vector<AllocationIndexMap> Snapshot() const;
  // NEW (durable writers P2): whether `page` is an allocation-map page of the chain as the index last published it; LOCK-FREE (safe from inside a
  // write issued under the allocation mutex, e.g. a management write scope).
  bool IsMapPage(std::uint64_t page) const noexcept;
  // NEW (growth S4): the chain's last map and its length (O(1); the growth operation's input, instead of copying the whole snapshot).
  bool ChainTail(AllocationIndexMap& last, u64& map_count) const;

  // The one growth mutation (management thread, after the page-zero commit): the new total and the appended maps. The last map of the
  // chain gains the slots that became live; each appended map starts with its live slots minus its allocated ones. Refuses (index
  // unchanged) a non-increasing total, a non-contiguous or non-covering set of appended maps. Short and in-memory.
  AllocationWriteError PublishGrowth(u64 new_total_pages, std::span<const AppendedMap> appended) noexcept;
  // The publication window of a growth operation (design G5/G6, addendum section 3): the management thread holds this lock for the ONE
  // write that touches a published map page (the `next` link, one 512-byte unit) so no allocation reads that page mid-write. Hold it only
  // for that write (no sync, no heavy work inside); release it BEFORE PublishGrowth, which takes the same (non-recursive) mutex.
  std::unique_lock<std::mutex> LockAllocation() { return std::unique_lock<std::mutex>(mutex_); }

  // A held allocation: the allocation mutex is locked from Begin to destruction. PlanAllocate reads ONE map page and adds the writes to
  // the caller's plan; Commit (after the plan ran) updates the counts. At most one allocation per Session, like AllocationMapChain.
  class Session {
   public:
    Session(Session&&) noexcept;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session& operator=(Session&&) = delete;
    ~Session();
    bool ok() const noexcept { return error_ == AllocationWriteError::none; }
    AllocationWriteError error() const noexcept { return error_; }
    AllocationMapChain::Planned PlanAllocate(scratchbird::storage::disk::CarefulWritePlan& plan, const PageAllocationRequest& request) noexcept;
    // Call once the planned writes (the record-first plan, if any, and the plan) have all succeeded.
    void Commit(const AllocationMapChain::Planned& planned) noexcept;

   private:
    friend class AllocationMapIndex;
    Session(AllocationMapIndex& index, scratchbird::storage::disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept;
    AllocationMapIndex* index_;
    scratchbird::storage::disk::CarefulWriteSink* sink_;
    AllocationMapBinding binding_;
    std::unique_lock<std::mutex> lock_;
    AllocationWriteError error_ = AllocationWriteError::invalid_request;
    std::size_t picked_ = 0;
    bool planned_ = false, refused_ = false, committed_ = false, system_ = false, reserve_used_ = false;
    std::vector<byte> image_;
  };
  Session Begin(scratchbird::storage::disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept;

  // A stand-alone allocation through the index (what AllocatePage does when the binding carries one).
  PageAllocationResult AllocateOnePage(scratchbird::storage::disk::CarefulWriteSink& sink, const AllocationMapBinding& binding,
                                const PageAllocationRequest& request, scratchbird::storage::disk::CarefulWriteBarrierPolicy policy) noexcept;

 private:
  friend class Session;
  AllocationWriteError BuildLocked(scratchbird::storage::disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept;
  void PublishMapPagesLocked() noexcept;
  void Notify(bool refused, GrowthReason reason = GrowthReason::allocation_refused) noexcept;

  mutable std::mutex mutex_;  // the allocation mutex; also guards maps_ and cursor_
  std::vector<AllocationIndexMap> maps_;
  std::size_t cursor_ = 0;  // no map before it has a free slot
  u32 page_size_ = 0;
  std::atomic<bool> built_{false};
  std::atomic<u64> total_{0}, free_{0}, maps_count_{0}, reserve_{0}, reserve_floor_{0}, low_water_{0};
  std::atomic<bool> low_water_posted_{false};
  std::atomic<std::shared_ptr<const std::vector<std::uint64_t>>> map_pages_;
  std::atomic<GrowthRequestSink*> sink_{nullptr};
  std::atomic<FreeCountObserver*> observer_{nullptr};
  std::atomic<std::uint32_t> observer_inflight_{0};  // calls into the observer in progress (ClearFreeCountObserverAndWait)
};

}  // namespace scratchbird::storage::page
