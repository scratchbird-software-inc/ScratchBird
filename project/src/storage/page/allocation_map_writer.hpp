// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "allocation_map_inplace_page.hpp"
#include "careful_write.hpp"
#include "filespace_page_zero.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_ALLOCATION_MAP_IN_PLACE
// Allocation from the in-place allocation map by careful write (owner ruling
// Q22 = 1, 2026-11-07; FirebirdSQL PAG_allocate). An allocation writes, in
// order and each durable before the next:
//   1. the page's 128-byte record into its free slot;
//   2. the slot's state: free -> allocated.
// When the record and the state lie in the same 512-byte unit they are still
// two writes of that unit, in that order (owner Q76 = 1, 2026-11-13; the
// record-before-state order of allocation_map_inplace_page.hpp): first the
// unit with the new record and the old state, durable, then the unit with
// both, so a write torn anywhere leaves a valid map. A plan holds one node per
// extent, so the first is returned in Planned for the caller to run, durable,
// before the plan (PlanAllocationRecordFirst). The caller orders
// what depends on the page after the last map write: the new page's image,
// then the page that links to it (FirebirdSQL: the new page depends on the
// page inventory page; pag.cpp:736). A crash after 1 leaves a record over a
// free slot, which readers ignore and the next allocation of that slot
// overwrites; after 2, an allocated page that nothing reaches yet, which is
// wasted space (owner ruling Q17 = 1) until something links it.
//
// The slot chosen is the lowest free slot of the chain. Pages are never freed
// here (sweep and garbage collection come later), and this module never
// extends the filespace (growth is a management operation, design-addendum-
// threading.md): with no free slot the allocation is refused as filespace_full
// with no write. Page zero's free-page counter is a non-authoritative hint
// (owner Q5, 2026-12-02): the in-place family is not cross-checked against it.
// The file is authoritative. OLD: the chain was read through the sink for every
// plan (O(file) I/O per allocation). NEW (growth S3): a caller that holds an
// AllocationMapIndex (allocation_map_index.hpp) allocates through it: the index
// is built once from the chain, an allocation reads ONE map page, and it is
// thread-safe (one allocation mutex; see that header). The stand-alone Load /
// PlanAllocate / AllocatePage keep working without an index (one writer; not
// thread-safe).
//
// SB_CLARIFY_ALLOCATION_MAP_V2 (growth S2): a slot is allocatable only when its
// page lies inside page zero's total_pages ("beyond extent" slots of a full-
// coverage version-2 map are never offered). The total comes from the binding
// (total_pages) or, when it is 0, from page zero, read through the sink.

enum class AllocationWriteError : std::uint8_t {
  none,
  invalid_request,   // bad binding or request; nothing read
  io_failure,        // a read failed; nothing written
  invalid_map,       // the chain on disk is not a valid in-place map (W4d-3b: a head
                     // page of any other family, the removed sealed one included,
                     // is an unknown family)
  filespace_full,    // no free slot
  plan_refused,      // the caller's plan refused the nodes (for example an overlapping unit)
  write_failed,      // a write or sync failed (stand-alone allocation only)
  // NEW (growth S3, one code per cause): free pages remain but only the system reserve; a user-owned allocation is refused (a
  // system-owned one may use it).
  reserve_reached,
  // NEW (growth S3): the in-memory index disagrees with the map page just read (no write was issued); the index is dropped, re-Build it.
  index_inconsistent,
};
const char* AllocationWriteErrorName(AllocationWriteError error) noexcept;

class AllocationMapIndex;

struct AllocationMapBinding {
  scratchbird::core::platform::Uuid database_uuid;
  // Page-zero root kind 3: the first allocation map page.
  scratchbird::storage::disk::FilespaceRootReference allocation_root;
  std::size_t maximum_chain_pages = 1u << 16;
  // NEW (growth S2): the filespace's page-zero total_pages (the capacity truth). 0 = read it from page zero through the sink.
  u64 total_pages = 0;
  // NEW (growth S3): the allocation index of this filespace, or null for the stand-alone path. Not owned.
  AllocationMapIndex* index = nullptr;
};

// What the allocated page will be. The identities are the caller's UUIDv7s.
// The creator is a transaction (UUIDv7 and local number), or neither for a
// page the system allocates for itself.
struct PageAllocationRequest {
  u32 page_type = 0;
  scratchbird::core::platform::Uuid owner_uuid;
  scratchbird::core::platform::Uuid page_uuid;
  scratchbird::core::platform::Uuid allocation_uuid;
  scratchbird::core::platform::Uuid creator_transaction_uuid;
  u64 creator_local_transaction_id = 0;
  // NEW (growth S3): true for an allocation the system makes for itself (transaction/session chains, evidence): it may use the reserve.
  bool system_owned = false;
};

// The map chain as read from the file, edited in memory while a plan is
// built. One allocation per plan: a second would share the chain's units.
class AllocationMapChain {
 public:
  struct LoadResult;
  static LoadResult Load(scratchbird::storage::disk::CarefulWriteSink& sink, const AllocationMapBinding& binding) noexcept;

  struct Planned {
    AllocationWriteError error = AllocationWriteError::invalid_request;
    NativeAllocationError map_error = NativeAllocationError::none;
    u64 page_number = 0;
    // The last map write: the caller orders the new page after it.
    scratchbird::storage::disk::CarefulWriteNodeId last_node = scratchbird::storage::disk::kCarefulWriteNoNode;
    u32 map_writes = 0;  // always 2 (Q76 = 1)
    // Owner Q76 = 1: when the record shares the state's unit, the record's
    // write (that unit with the new record and the old state, and its
    // preimage) must be durable before the plan runs; empty otherwise, when
    // both writes are in the plan.
    u64 record_first_offset = 0;
    std::vector<byte> record_first_image, record_first_preimage;
    bool record_first() const noexcept { return !record_first_image.empty(); }
    bool ok() const noexcept { return error == AllocationWriteError::none; }
  };
  // Adds the allocation's map writes to `plan` (with their preimages and
  // order) and applies them to this in-memory chain. Nothing is written.
  Planned PlanAllocate(scratchbird::storage::disk::CarefulWritePlan& plan, const PageAllocationRequest& request) noexcept;

  u32 page_size() const noexcept { return page_size_; }
  // NEW (growth S2): page zero's total (the capacity truth), not the map header's formatted total.
  u64 total_pages() const noexcept { return total_pages_; }
  std::size_t map_pages() const noexcept { return pages_.size(); }
  // Free slots in the chain that lie inside total_pages (a slot holding a leftover record counts as free; a beyond-extent slot never).
  u64 free_slots() const noexcept;
  // NEW (growth S3): the per-map summary (no images), for building the index.
  u64 map_page(std::size_t i) const noexcept { return pages_[i]; }
  u64 map_generation(std::size_t i) const noexcept { return generations_[i]; }
  u64 map_first_page(std::size_t i) const noexcept { return first_page_[i]; }
  u32 map_slots(std::size_t i) const noexcept { return slots_[i]; }
  u64 map_free_slots(std::size_t i) const noexcept;

 private:
  u32 page_size_ = 0;
  u64 total_pages_ = 0;
  std::vector<u64> pages_;        // map page numbers in chain order
  std::vector<u64> generations_;  // the generation each map page was reached with
  std::vector<u64> first_page_;   // first covered page of each
  std::vector<u32> slots_;        // pages covered by each
  std::vector<byte> images_;      // the map pages back to back
  bool planned_ = false;
};

struct AllocationMapChain::LoadResult {
  AllocationWriteError error = AllocationWriteError::invalid_request;
  NativeAllocationError map_error = NativeAllocationError::none;
  scratchbird::storage::disk::BoundedIoResult io{};  // the failing read
  std::optional<AllocationMapChain> chain;
  bool ok() const noexcept { return error == AllocationWriteError::none && chain.has_value(); }
};

// One step of a chain walk (NEW, growth S3): a decoded map page and where it sits. `image` is valid during the visitor call only.
struct AllocationChainStep {
  std::size_t ordinal = 0;
  u64 page_number = 0, generation = 0, first_page = 0;
  u32 slots = 0;
  u64 free_live_slots = 0;  // free slots inside total_pages (leftover records count as free)
  std::span<const byte> image;
};
// Walks the chain from the allocation root exactly as Load does (same invariants, same bounds: total_pages is page zero's, the walk stops
// at the map containing the last page, a link on it is ignored), calling `visit` for each map without retaining any image. Returns the
// error (none on success) and sets `total_pages` (page zero's) and `page_size`.
AllocationWriteError WalkAllocationChain(scratchbird::storage::disk::CarefulWriteSink& sink, const AllocationMapBinding& binding,
                                         const std::function<void(const AllocationChainStep&)>& visit, u64& total_pages,
                                         u32& page_size, NativeAllocationError& map_error,
                                         scratchbird::storage::disk::BoundedIoResult& io) noexcept;

// Plans the record and state writes of ONE slot of a map page image held by the caller (the image is edited in place); the same plan
// shape PlanAllocate produces. `map_page` is the map page's own page number.
AllocationMapChain::Planned PlanSlotAllocation(scratchbird::storage::disk::CarefulWritePlan& plan, std::span<byte> image, u64 map_page,
                                               u64 first_page, u32 slot, u32 page_size, const PageAllocationRequest& request) noexcept;
// Validates a request the way PlanAllocate does (page type registered, UUIDv7 identities, creator shape).
bool PageAllocationRequestValid(const PageAllocationRequest& request) noexcept;

// Adds a planned allocation's record-first write (Q76 = 1) to its own plan;
// refused when the allocation has none.
scratchbird::storage::disk::CarefulWriteAddResult PlanAllocationRecordFirst(
    scratchbird::storage::disk::CarefulWritePlan& plan, const AllocationMapChain::Planned& planned);

// A stand-alone allocation: load, plan, execute. The page is allocated and
// unformatted; what the caller writes into it and links is the caller's.
struct PageAllocationResult {
  AllocationWriteError error = AllocationWriteError::invalid_request;
  NativeAllocationError map_error = NativeAllocationError::none;
  u64 page_number = 0;
  scratchbird::storage::disk::CarefulWriteError write_error = scratchbird::storage::disk::CarefulWriteError::none;
  scratchbird::storage::disk::BoundedIoResult io{};
  u32 writes = 0, syncs = 0;
  // True when a write or sync was attempted before the failure: the file may
  // hold the record (a leftover) or the allocation (an unreached page).
  bool attempted = false;
  bool ok() const noexcept { return error == AllocationWriteError::none; }
};
PageAllocationResult AllocatePage(scratchbird::storage::disk::CarefulWriteSink& sink,
                                  const AllocationMapBinding& binding, const PageAllocationRequest& request,
                                  scratchbird::storage::disk::CarefulWriteBarrierPolicy policy =
                                      scratchbird::storage::disk::CarefulWriteBarrierPolicy::trust_forced_writes) noexcept;

}  // namespace scratchbird::storage::page
