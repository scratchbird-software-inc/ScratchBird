// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "allocation_map_index.hpp"

#include "native_common_page_header.hpp"

#include <algorithm>
#include <new>

namespace scratchbird::storage::page {
namespace {
namespace disk = scratchbird::storage::disk;
using E = AllocationWriteError;
using S = NativeAllocationState;
S StateOf(std::span<const byte> image, u32 slot) {
  return static_cast<S>((image[kAllocationMapInplaceStatesOffset + slot / 2] >> (4 * (slot % 2))) & 15);
}
u64 Live(u64 first, u32 slots, u64 total) { return total > first ? std::min<u64>(slots, total - first) : 0; }
}  // namespace

AllocationWriteError AllocationMapIndex::BuildLocked(disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept {
  try {
    std::vector<AllocationIndexMap> maps;
    u64 total = 0, free_total = 0;
    u32 page_size = 0;
    NativeAllocationError map_error = NativeAllocationError::none;
    disk::BoundedIoResult io{};
    auto plain = binding;
    plain.index = nullptr;
    const auto error = WalkAllocationChain(
        sink, plain,
        [&](const AllocationChainStep& step) {
          maps.push_back({step.page_number, step.generation, step.first_page, step.slots, step.free_live_slots});
          free_total += step.free_live_slots;
        },
        total, page_size, map_error, io);
    if (error != E::none) return error;
    maps_ = std::move(maps);
    page_size_ = page_size;
    cursor_ = 0;
    while (cursor_ < maps_.size() && !maps_[cursor_].free) ++cursor_;
    total_.store(total, std::memory_order_release);
    free_.store(free_total, std::memory_order_release);
    maps_count_.store(maps_.size(), std::memory_order_release);
    PublishMapPagesLocked();
    built_.store(true, std::memory_order_release);
    return E::none;
  } catch (const std::bad_alloc&) {
    return E::invalid_request;
  }
}

AllocationWriteError AllocationMapIndex::Build(disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept {
  std::unique_lock lock(mutex_);
  if (built_.load(std::memory_order_acquire)) return E::none;
  return BuildLocked(sink, binding);
}

void AllocationMapIndex::Reset() noexcept {
  std::unique_lock lock(mutex_);
  built_.store(false, std::memory_order_release);
  maps_.clear();
  cursor_ = 0;
  total_.store(0, std::memory_order_release);
  free_.store(0, std::memory_order_release);
  maps_count_.store(0, std::memory_order_release);
  PublishMapPagesLocked();
}

// SB_ALLOCATION_MAP_INDEX_MAP_PAGES (durable writers P2): the map pages as a copy-on-write sorted list, published whole, so a write scope (the
// management port's) can ask "is this page an allocation map" WITHOUT the allocation mutex: the scope is consulted from inside a write that an
// allocation Session issues while holding that (non-recursive) mutex.
void AllocationMapIndex::PublishMapPagesLocked() noexcept {
  try {
    auto pages = std::make_shared<std::vector<std::uint64_t>>();
    pages->reserve(maps_.size());
    for (const auto& m : maps_) pages->push_back(m.page);
    std::sort(pages->begin(), pages->end());
    map_pages_.store(std::shared_ptr<const std::vector<std::uint64_t>>(std::move(pages)), std::memory_order_release);
  } catch (...) {
  }
}
bool AllocationMapIndex::IsMapPage(std::uint64_t page) const noexcept {
  const auto pages = map_pages_.load(std::memory_order_acquire);
  return pages && std::binary_search(pages->begin(), pages->end(), page);
}

std::vector<AllocationIndexMap> AllocationMapIndex::Snapshot() const {
  std::unique_lock lock(mutex_);
  return maps_;
}

bool AllocationMapIndex::ChainTail(AllocationIndexMap& last, u64& map_count) const {
  std::unique_lock lock(mutex_);
  if (!built_.load(std::memory_order_acquire) || maps_.empty()) return false;
  last = maps_.back();
  map_count = maps_.size();
  return true;
}

AllocationWriteError AllocationMapIndex::PublishGrowth(u64 new_total, std::span<const AppendedMap> appended) noexcept {
  try {
    u64 free_after = 0, total_after = 0;
    {
      std::unique_lock lock(mutex_);
      if (!built_.load(std::memory_order_acquire) || maps_.empty()) return E::invalid_request;
      const u64 old_total = total_.load(std::memory_order_relaxed);
      if (new_total <= old_total) return E::invalid_request;
      u64 end = maps_.back().first_page + maps_.back().slots;
      // Validate everything before the first change: contiguous, each map's own slot 0 inside its live range, coverage reaches the total.
      u64 expect = end;
      for (const auto& m : appended) {
        const u64 live = Live(m.first_page, m.slots, new_total);
        if (m.first_page != expect || !m.slots || !m.generation || m.allocated_live > live || !m.allocated_live) return E::invalid_request;
        expect += m.slots;
      }
      if (expect < new_total) return E::invalid_request;
      // The last old map gains the slots that became live (beyond-extent slots below the new total).
      auto& last = maps_.back();
      const u64 gained = Live(last.first_page, last.slots, new_total) - Live(last.first_page, last.slots, old_total);
      const auto old_last_index = maps_.size() - 1;
      last.free += gained;
      u64 delta = gained;
      for (const auto& m : appended) {
        AllocationIndexMap entry{m.page, m.generation, m.first_page, m.slots, Live(m.first_page, m.slots, new_total) - m.allocated_live};
        delta += entry.free;
        maps_.push_back(entry);
      }
      cursor_ = std::min(cursor_, old_last_index);
      while (cursor_ < maps_.size() && !maps_[cursor_].free) ++cursor_;
      total_.store(new_total, std::memory_order_release);
      free_.store(free_.load(std::memory_order_relaxed) + delta, std::memory_order_release);
      maps_count_.store(maps_.size(), std::memory_order_release);
    PublishMapPagesLocked();
      free_after = free_.load(std::memory_order_relaxed);
      total_after = new_total;
    }
    // The growth lifted free: re-arm the low-water latch when free is above the mark again (the next crossing posts once more).
    if (free_after > low_water_.load(std::memory_order_acquire)) low_water_posted_.store(false, std::memory_order_release);
    observer_inflight_.fetch_add(1, std::memory_order_acq_rel);
    if (auto* observer = observer_.load(std::memory_order_acquire)) observer->FreeCountChanged(free_after, total_after);
    observer_inflight_.fetch_sub(1, std::memory_order_acq_rel);
    return E::none;
  } catch (const std::bad_alloc&) {
    return E::invalid_request;
  }
}

void AllocationMapIndex::Notify(bool refused, GrowthReason reason) noexcept {
  const u64 free = free_.load(std::memory_order_acquire), total = total_.load(std::memory_order_acquire);
  observer_inflight_.fetch_add(1, std::memory_order_acq_rel);
  if (auto* observer = observer_.load(std::memory_order_acquire)) observer->FreeCountChanged(free, total);
  observer_inflight_.fetch_sub(1, std::memory_order_acq_rel);
  auto* sink = sink_.load(std::memory_order_acquire);
  if (refused) {
    if (sink) sink->PostGrowthRequest({total, free, reserve_pages(), true, reason});
    return;
  }
  // The PAMA allocation envelope (growth S9): O(1) compare of (free + released: no released state exists yet) with the low-water mark, once per crossing.
  const u64 low_water = low_water_.load(std::memory_order_acquire);
  if (low_water && free <= low_water && sink && !low_water_posted_.exchange(true, std::memory_order_acq_rel))
    sink->PostGrowthRequest({total, free, reserve_pages(), true, GrowthReason::low_water});
}

AllocationWriteError AllocationMapIndex::Rebuild(disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept {
  std::unique_lock lock(mutex_);
  built_.store(false, std::memory_order_release);
  maps_.clear();
  cursor_ = 0;
  total_.store(0, std::memory_order_release);
  free_.store(0, std::memory_order_release);
  maps_count_.store(0, std::memory_order_release);
  PublishMapPagesLocked();
  const auto error = BuildLocked(sink, binding);
  if (error == E::none) low_water_posted_.store(false, std::memory_order_release);
  return error;
}

AllocationMapIndex::Session::Session(AllocationMapIndex& index, disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept
    : index_(&index), sink_(&sink), binding_(binding), lock_(index.mutex_) {
  binding_.index = nullptr;
  error_ = E::none;
  if (!index.built_.load(std::memory_order_acquire)) error_ = index.BuildLocked(sink, binding_);
}

AllocationMapIndex::Session::Session(Session&& other) noexcept
    : index_(other.index_),
      sink_(other.sink_),
      binding_(std::move(other.binding_)),
      lock_(std::move(other.lock_)),
      error_(other.error_),
      picked_(other.picked_),
      planned_(other.planned_),
      refused_(other.refused_),
      committed_(other.committed_),
      system_(other.system_),
      reserve_used_(other.reserve_used_),
      image_(std::move(other.image_)) {
  other.index_ = nullptr;
}

AllocationMapIndex::Session::~Session() {
  if (!index_) return;
  const bool notify = committed_ || refused_;
  const bool refused = refused_ || reserve_used_;
  const auto reason = refused_ ? GrowthReason::allocation_refused : GrowthReason::reserve_used;
  if (lock_.owns_lock()) lock_.unlock();
  if (notify) index_->Notify(refused, reason);  // outside the allocation mutex
}

AllocationMapIndex::Session AllocationMapIndex::Begin(disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept {
  return Session(*this, sink, binding);
}

AllocationMapChain::Planned AllocationMapIndex::Session::PlanAllocate(disk::CarefulWritePlan& plan, const PageAllocationRequest& request) noexcept {
  AllocationMapChain::Planned out;
  if (!ok() || planned_ || !PageAllocationRequestValid(request)) return out;
  planned_ = true;
  system_ = request.system_owned;
  try {
    auto& idx = *index_;
    const u64 free = idx.free_.load(std::memory_order_relaxed), total = idx.total_.load(std::memory_order_relaxed);
    const u64 reserve = idx.reserve_pages();
    if (!free) {
      refused_ = true;
      out.error = E::filespace_full;
      return out;
    }
    if (!request.system_owned && free <= reserve) {
      refused_ = true;
      out.error = E::reserve_reached;
      return out;
    }
    while (idx.cursor_ < idx.maps_.size() && !idx.maps_[idx.cursor_].free) ++idx.cursor_;
    if (idx.cursor_ >= idx.maps_.size()) {  // free > 0 but no map has a free slot: the counts disagree
      out.error = E::index_inconsistent;
      return out;
    }
    const auto& entry = idx.maps_[idx.cursor_];
    image_.resize(idx.page_size_);
    const auto io = sink_->ReadAt(entry.page * idx.page_size_, image_);
    if (!io.ok() || io.bytes_transferred != idx.page_size_) {
      out.error = E::io_failure;
      return out;
    }
    // The page read is validated like the chain walk validates it (header binding, generation, family decode).
    std::vector<S> states(entry.slots);
    std::vector<NativeAllocationRecord> records(entry.slots);
    const disk::NativeCommonPageHeaderBinding expected{
        {binding_.database_uuid, binding_.allocation_root.filespace_uuid, binding_.allocation_root.page_size_profile_uuid},
        entry.page, entry.generation, 3, {}};
    const auto decoded = DecodeAllocationMapInplaceInto(image_, states, records, &expected);
    if (!decoded.ok() || decoded.view->map.first_page != entry.first_page || decoded.view->slots != entry.slots) {
      out.error = E::index_inconsistent;
      out.map_error = decoded.error;
      return out;
    }
    const u64 live = Live(entry.first_page, entry.slots, total);
    for (u32 slot = 0; slot < live; ++slot) {
      if (StateOf(image_, slot) != S::free) continue;
      picked_ = idx.cursor_;
      return PlanSlotAllocation(plan, image_, entry.page, entry.first_page, slot, idx.page_size_, request);
    }
    out.error = E::index_inconsistent;  // the index said free > 0 here, the page says none
    return out;
  } catch (const std::bad_alloc&) {
    out.error = E::invalid_request;
    return out;
  }
}

void AllocationMapIndex::Session::Commit(const AllocationMapChain::Planned& planned) noexcept {
  if (!ok() || !planned_ || committed_ || !planned.ok()) return;
  auto& idx = *index_;
  auto& entry = idx.maps_[picked_];
  if (entry.free) --entry.free;
  const u64 free = idx.free_.load(std::memory_order_relaxed);
  if (free) idx.free_.store(free - 1, std::memory_order_release);
  committed_ = true;
  // Owner decision 5 (growth S4): a chain-growth allocation is an allocation-style call (system_owned, may use the reserve) and ALSO posts the
  // growth request once it has spent into the reserve (free after <= reserve), so the growth lands before the reserve is gone.
  if (system_ && free - (free ? 1 : 0) <= idx.reserve_pages()) reserve_used_ = true;
}

PageAllocationResult AllocationMapIndex::AllocateOnePage(disk::CarefulWriteSink& sink, const AllocationMapBinding& binding,
                                                  const PageAllocationRequest& request,
                                                  disk::CarefulWriteBarrierPolicy policy) noexcept {
  PageAllocationResult out;
  try {
    if (!PageAllocationRequestValid(request)) return out;
    auto session = Begin(sink, binding);
    if (!session.ok()) {
      out.error = session.error();
      return out;
    }
    disk::CarefulWritePlan plan;
    const auto planned = session.PlanAllocate(plan, request);
    if (!planned.ok()) {
      out.error = planned.error;
      out.map_error = planned.map_error;
      return out;
    }
    disk::CarefulWriteResult r;
    bool earlier = false;
    if (planned.record_first()) {
      disk::CarefulWritePlan first;
      if (!PlanAllocationRecordFirst(first, planned).ok()) {
        out.error = E::plan_refused;
        return out;
      }
      r = first.Execute(sink, policy);
      out.writes = r.written;
      out.syncs = r.syncs;
      earlier = r.written > 0;
    }
    if (r.ok()) {
      r = plan.Execute(sink, policy);
      out.writes += r.written;
      out.syncs += r.syncs;
    }
    out.write_error = r.error;
    out.io = r.io;
    if (r.ok()) {
      session.Commit(planned);
      out.page_number = planned.page_number;
      out.error = E::none;
      return out;
    }
    using W = disk::CarefulWriteError;
    out.attempted = earlier || r.written > 0 || r.syncs > 0 || r.error == W::write_failed || r.error == W::barrier_sync_failed ||
                    r.error == W::final_sync_failed || r.error == W::sink_exception;
    out.error = out.attempted                         ? E::write_failed
                : r.error == W::preimage_read_failed ? E::io_failure
                : r.error == W::preimage_mismatch    ? E::invalid_map
                                                     : E::plan_refused;
    return out;
  } catch (...) {
    out.error = E::invalid_request;
    return out;
  }
}

}  // namespace scratchbird::storage::page
