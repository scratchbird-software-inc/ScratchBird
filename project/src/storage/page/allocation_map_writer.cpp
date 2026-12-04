// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "allocation_map_writer.hpp"
#include "allocation_map_index.hpp"
#include "native_common_page_header.hpp"
#include "uuid.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <new>
#include <unordered_set>

namespace scratchbird::storage::page {
namespace {
namespace disk = scratchbird::storage::disk;
using E = AllocationWriteError;
using disk::CarefulWriteError;
using S = NativeAllocationState;
constexpr std::size_t kStates = kAllocationMapInplaceStatesOffset;
constexpr std::size_t kUnit = kAllocationMapInplaceWriteUnitBytes;

S SlotState(std::span<const byte> image, u32 slot) {
  return static_cast<S>((image[kStates + slot / 2] >> (4 * (slot % 2))) & 15);
}
bool V7(const Uuid& id) { return scratchbird::core::uuid::IsEngineIdentityUuid(id); }
bool RequestValid(const PageAllocationRequest& r) {
  if (!r.page_type || !disk::IsRegisteredNativePageType(r.page_type) || !V7(r.owner_uuid) || !V7(r.page_uuid) ||
      !V7(r.allocation_uuid))
    return false;
  if (r.creator_transaction_uuid.is_nil()) return r.creator_local_transaction_id == 0;
  return V7(r.creator_transaction_uuid) && r.creator_local_transaction_id != 0;
}
}  // namespace

const char* AllocationWriteErrorName(AllocationWriteError error) noexcept {
  switch (error) {
    case E::none: return "none";
    case E::invalid_request: return "invalid_request";
    case E::io_failure: return "io_failure";
    case E::invalid_map: return "invalid_map";
    case E::filespace_full: return "filespace_full";
    case E::plan_refused: return "plan_refused";
    case E::write_failed: return "write_failed";
    case E::reserve_reached: return "reserve_reached";
    case E::index_inconsistent: return "index_inconsistent";
  }
  return "unknown";
}

bool PageAllocationRequestValid(const PageAllocationRequest& request) noexcept { return RequestValid(request); }

AllocationWriteError WalkAllocationChain(disk::CarefulWriteSink& sink, const AllocationMapBinding& binding,
                                         const std::function<void(const AllocationChainStep&)>& visit, u64& total_pages,
                                         u32& page_size_out, NativeAllocationError& map_error,
                                         disk::BoundedIoResult& io_out) noexcept {
  try {
    map_error = NativeAllocationError::none;
    const auto& root = binding.allocation_root;
    const auto* profile = disk::FindCanonicalFilespacePageProfile(root.page_size_profile_uuid);
    if (binding.database_uuid.is_nil() || root.kind != 3 || root.page_type != 3 || !root.page_number || !root.page_generation ||
        !profile || !binding.maximum_chain_pages)
      return E::invalid_request;
    const u32 page_size = profile->page_size_bytes;
    const u32 slots = AllocationMapInplaceSlotsPerPage(page_size);
    if (!slots) return E::invalid_request;
    page_size_out = page_size;
    // NEW (growth S2): the capacity truth is page zero's total_pages. The binding carries it; without one it is read (and decoded, so
    // its integrity is checked) from page zero through the sink. OLD: the map header's total was used.
    u64 total = binding.total_pages;
    if (!total) {
      const std::size_t region = disk::FilespacePageZeroRegionBytes(page_size);
      std::vector<byte> zero(region);
      const auto io = sink.ReadAt(0, zero);
      if (!io.ok() || io.bytes_transferred != region) {
        io_out = io;
        return E::io_failure;
      }
      const auto decoded = disk::DecodeFilespacePageZero(zero.data(), zero.size(), nullptr);
      if (!decoded.ok() || decoded.record->bootstrap.database_uuid != binding.database_uuid ||
          decoded.record->bootstrap.page_size_bytes != page_size) {
        map_error = NativeAllocationError::invalid_filespace;
        return E::invalid_map;
      }
      total = decoded.record->total_pages;
    }
    total_pages = total;
    std::vector<byte> buffer(page_size);
    std::vector<S> states(slots);
    std::vector<NativeAllocationRecord> records(slots);
    std::unordered_set<u64> seen;
    u64 page = root.page_number, generation = root.page_generation, covered = 0, previous_total = 0;
    for (std::size_t i = 0;; ++i) {
      // SB_CLARIFY_CHAIN_LIMIT_FROM_FILE (native growth S5, design risk 3 / Q18). OLD: the walk refused a chain longer than the binding's fixed
      // maximum_chain_pages (65536). NEW: a valid chain never has more than ceil(total_pages / slots) maps, so the bound is the larger of the
      // binding's value and the file's own need (a cycle is caught by `seen`, a runaway by `page >= total`): the limit scales with the file.
      if (i >= std::max<u64>(binding.maximum_chain_pages, total / slots + 2) || page > std::numeric_limits<u64>::max() / page_size || page >= total) {
        map_error = NativeAllocationError::chain_mismatch;
        return E::invalid_map;
      }
      const std::span<byte> image(buffer);
      const auto io = sink.ReadAt(page * page_size, image);
      if (!io.ok() || io.bytes_transferred != page_size) {
        io_out = io;
        return E::io_failure;
      }
      if (!IsAllocationMapInplaceImage(image)) {
        map_error = i == 0 ? NativeAllocationError::invalid_family : NativeAllocationError::chain_mismatch;
        return E::invalid_map;
      }
      const disk::NativeCommonPageHeaderBinding expected{
          {binding.database_uuid, root.filespace_uuid, root.page_size_profile_uuid}, page, generation, 3, {}};
      const auto decoded = DecodeAllocationMapInplaceInto(image, states, records, &expected);
      if (!decoded.ok()) {
        map_error = decoded.error;
        return E::invalid_map;
      }
      const auto& view = *decoded.view;
      // SB_CLARIFY_ALLOCATION_MAP_V2: the map's total is its FORMAT total: never above page zero's, never decreasing, beyond its first page.
      if (view.sequence != i || view.map.object_uuid != root.object_uuid || view.map.first_page != covered ||
          view.map.total_pages > total || view.map.total_pages < previous_total || view.map.total_pages <= view.map.first_page) {
        map_error = NativeAllocationError::chain_mismatch;
        return E::invalid_map;
      }
      previous_total = view.map.total_pages;
      const u64 live = total > view.map.first_page ? std::min<u64>(view.slots, total - view.map.first_page) : 0;
      u64 free_live = 0;
      for (u64 slot = 0; slot < view.slots; ++slot) {
        if (slot < live) {
          if (states[slot] == S::free) ++free_live;
        } else if (states[slot] != S::free || !AllocationMapInplaceSlotRecordEmpty(image, static_cast<u32>(slot))) {
          map_error = NativeAllocationError::beyond_extent_slot_used;
          return E::invalid_map;
        }
      }
      AllocationChainStep step;
      step.ordinal = i;
      step.page_number = page;
      step.generation = generation;
      step.first_page = view.map.first_page;
      step.slots = view.slots;
      step.free_live_slots = free_live;
      step.image = image;
      visit(step);
      covered += view.slots;
      if (covered >= total) return E::none;  // the map holding the last page; a link on it (an unpublished growth) is ignored
      seen.insert(page);
      if (!view.next_page || seen.count(view.next_page)) {
        map_error = view.next_page ? NativeAllocationError::chain_mismatch : NativeAllocationError::invalid_range;
        return E::invalid_map;
      }
      page = view.next_page;
      generation = view.next_generation;
    }
  } catch (const std::bad_alloc&) {
    return E::invalid_request;
  } catch (const std::length_error&) {
    return E::invalid_request;
  }
}

AllocationMapChain::LoadResult AllocationMapChain::Load(disk::CarefulWriteSink& sink,
                                                        const AllocationMapBinding& binding) noexcept {
  LoadResult out;
  try {
    AllocationMapChain chain;
    u64 total = 0;
    u32 page_size = 0;
    const auto error = WalkAllocationChain(
        sink, binding,
        [&](const AllocationChainStep& step) {
          chain.images_.insert(chain.images_.end(), step.image.begin(), step.image.end());
          chain.pages_.push_back(step.page_number);
          chain.generations_.push_back(step.generation);
          chain.first_page_.push_back(step.first_page);
          chain.slots_.push_back(step.slots);
        },
        total, page_size, out.map_error, out.io);
    if (error != E::none) {
      out.error = error;
      return out;
    }
    chain.page_size_ = page_size;
    chain.total_pages_ = total;
    out.chain = std::move(chain);
    out.error = E::none;
    return out;
  } catch (const std::bad_alloc&) {
    out.error = E::invalid_request;
    return out;
  } catch (const std::length_error&) {
    out.error = E::invalid_request;
    return out;
  }
}

u64 AllocationMapChain::map_free_slots(std::size_t i) const noexcept {
  const auto image = std::span<const byte>(images_).subspan(i * page_size_, page_size_);
  const u64 live = total_pages_ > first_page_[i] ? std::min<u64>(slots_[i], total_pages_ - first_page_[i]) : 0;
  u64 count = 0;
  for (u32 slot = 0; slot < live; ++slot)
    if (SlotState(image, slot) == S::free) ++count;
  return count;
}

u64 AllocationMapChain::free_slots() const noexcept {
  u64 count = 0;
  for (std::size_t i = 0; i < pages_.size(); ++i) count += map_free_slots(i);
  return count;
}

AllocationMapChain::Planned PlanSlotAllocation(disk::CarefulWritePlan& plan, std::span<byte> image, u64 map_page, u64 first_page,
                                               u32 slot, u32 page_size, const PageAllocationRequest& request) noexcept {
  AllocationMapChain::Planned out;
  NativeAllocationRecord record;
  record.page_number = first_page + slot;
  record.allocation_uuid = request.allocation_uuid;
  record.page_uuid = request.page_uuid;
  record.owner_uuid = request.owner_uuid;
  record.creator_transaction_uuid = request.creator_transaction_uuid;
  record.creator_local_transaction_id = request.creator_local_transaction_id;
  record.page_generation = 1;
  record.page_type = request.page_type;
  const auto written = WriteAllocationMapInplaceRecord(image, slot, record);
  if (!written.ok()) {
    out.error = E::invalid_map;
    out.map_error = written.error;
    return out;
  }
  // The record's unit with the new record and the old state (Q76 = 1).
  std::array<byte, kUnit> record_unit{};
  std::copy_n(image.begin() + written.unit_offset, kUnit, record_unit.begin());
  const auto allocated = SetAllocationMapInplaceAllocated(image, slot);
  if (!allocated.ok()) {
    out.error = E::invalid_map;
    out.map_error = allocated.error;
    return out;
  }
  const u64 base = map_page * page_size;
  const auto unit = [&](u32 offset) { return std::span<const byte>(image).subspan(offset, kUnit); };
  if (written.unit_offset == allocated.unit_offset) {
    // Record and state in one unit (owner Q76 = 1, 2026-11-13): still two
    // writes, the record first and durable, then the state, so a write
    // torn anywhere in the unit leaves the old map, a leftover record over
    // a free slot, or the new map; never a state without its record. A
    // plan holds one node per extent, so the record's write is returned
    // for the caller to run before `plan` (PlanAllocationRecordFirst).
    try {
      out.record_first_image.assign(record_unit.begin(), record_unit.end());
      out.record_first_preimage.assign(written.preimage.begin(), written.preimage.end());
    } catch (...) {
      out.record_first_image.clear();
      out.record_first_preimage.clear();
      out.error = E::plan_refused;
      return out;
    }
    out.record_first_offset = base + written.unit_offset;
    const auto node = plan.Add(base + written.unit_offset, unit(written.unit_offset), std::span<const byte>(out.record_first_image));
    if (!node.ok()) {
      out.error = E::plan_refused;
      return out;
    }
    out.last_node = node.node;
    out.map_writes = 2;
  } else {
    const auto first = plan.Add(base + written.unit_offset, unit(written.unit_offset), std::span<const byte>(written.preimage));
    const auto second = plan.Add(base + allocated.unit_offset, unit(allocated.unit_offset), std::span<const byte>(allocated.preimage));
    if (!first.ok() || !second.ok() || plan.Before(first.node, second.node) != CarefulWriteError::none) {
      out.error = E::plan_refused;
      return out;
    }
    out.last_node = second.node;
    out.map_writes = 2;
  }
  out.page_number = record.page_number;
  out.error = E::none;
  return out;
}

AllocationMapChain::Planned AllocationMapChain::PlanAllocate(disk::CarefulWritePlan& plan,
                                                             const PageAllocationRequest& request) noexcept {
  Planned out;
  if (planned_ || !RequestValid(request)) return out;
  planned_ = true;  // one allocation per plan; the in-memory chain is edited below
  for (std::size_t i = 0; i < pages_.size(); ++i) {
    auto image = std::span<byte>(images_).subspan(i * page_size_, page_size_);
    // NEW (growth S2): only slots inside page zero's total are offered (OLD: every slot of the map).
    const u64 live = total_pages_ > first_page_[i] ? std::min<u64>(slots_[i], total_pages_ - first_page_[i]) : 0;
    for (u32 slot = 0; slot < live; ++slot) {
      if (SlotState(image, slot) != S::free) continue;
      return PlanSlotAllocation(plan, image, pages_[i], first_page_[i], slot, page_size_, request);
    }
  }
  out.error = E::filespace_full;
  return out;
}

disk::CarefulWriteAddResult PlanAllocationRecordFirst(disk::CarefulWritePlan& plan,
                                                      const AllocationMapChain::Planned& planned) {
  if (!planned.ok() || !planned.record_first()) return {CarefulWriteError::empty_image, disk::kCarefulWriteNoNode};
  return plan.Add(planned.record_first_offset, planned.record_first_image,
                  std::span<const byte>(planned.record_first_preimage));
}

PageAllocationResult AllocatePage(disk::CarefulWriteSink& sink, const AllocationMapBinding& binding,
                                  const PageAllocationRequest& request,
                                  disk::CarefulWriteBarrierPolicy policy) noexcept {
  PageAllocationResult out;
  try {
    if (!RequestValid(request)) return out;
    // NEW (growth S3): with an index the allocation reads ONE map page (OLD: the whole chain, every call).
    if (binding.index) return binding.index->AllocateOnePage(sink, binding, request, policy);
    auto loaded = AllocationMapChain::Load(sink, binding);
    if (!loaded.ok()) {
      out.error = loaded.error;
      out.map_error = loaded.map_error;
      out.io = loaded.io;
      return out;
    }
    disk::CarefulWritePlan plan;
    const auto planned = loaded.chain->PlanAllocate(plan, request);
    if (!planned.ok()) {
      out.error = planned.error;
      out.map_error = planned.map_error;
      return out;
    }
    // Owner Q76 = 1: a record sharing the state's unit is written, durable,
    // by its own plan first.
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
      out.page_number = planned.page_number;
      out.error = E::none;
      return out;
    }
    out.attempted = earlier || r.written > 0 || r.syncs > 0 || r.error == CarefulWriteError::write_failed ||
                    r.error == CarefulWriteError::barrier_sync_failed ||
                    r.error == CarefulWriteError::final_sync_failed || r.error == CarefulWriteError::sink_exception;
    out.error = out.attempted                                          ? E::write_failed
                : r.error == CarefulWriteError::preimage_read_failed ? E::io_failure
                : r.error == CarefulWriteError::preimage_mismatch    ? E::invalid_map
                                                                     : E::plan_refused;
    return out;
  } catch (...) {
    out.error = E::invalid_request;
    return out;
  }
}

}  // namespace scratchbird::storage::page
