// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "allocation_map_index.hpp"
#include "allocation_map_writer.hpp"
#include "careful_write.hpp"
#include "filespace_bootstrap.hpp"
#include "filespace_page_zero.hpp"
#include "management_port.hpp"
#include "uuid.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_NATIVE_FILESPACE_GROWTH (native file growth step S4; design 2027-01-20-native-growth-design/design.md section 3 G0-G7, threading
// addendum 2027-01-22-growth-s1-s3/design-addendum-threading.md; owner decisions 2026-12-03).
//
// THE GROWTH OPERATION. One call grows ONE filespace, on a MANAGEMENT thread (an agent in S9; a test thread now): never on a user's worker thread,
// never through the loop's hosted writer Operation, never making user work wait. Its I/O goes through a CarefulWriteSink (in production the
// thread-affine ManagementPort with its own descriptor); the heavy phases (G1 tail discard, G2 extension, G3 new map pages written into UNPUBLISHED
// space, G4 sync) take NO lock; only the short publication is serialized under the allocation index's mutex: the one 512-byte link write (G5), the
// one 384-byte page-zero write (G6, the write only: its sync and readback are outside) and the in-memory PublishGrowth (G7). The index is never
// read or changed by the heavy phases, so a user allocation never waits for growth I/O.
//
// CRASH SAFETY (owner Q1 = R2): page zero's total_pages is the ONLY commit. Every state before G6 leaves the file declared exactly as before plus an
// unaccounted tail (and possibly an unreferenced appended map page and an unpublished link) that every reader ignores and the next growth discards;
// a crash after G6 is the new size. No write-ahead log, no side file, no intent record outside page zero.
//
// G8 (the evidence row) is the agent's job; the result carries everything it needs.

// One cause per refusal; each has its own code (GrowthErrorCode). "uncertain" ones say whether a durable effect may exist.
enum class GrowthError : std::uint8_t {
  none,
  // G0 admission (no I/O effect)
  request_invalid,            // nil request or filespace UUID, zero request, bad environment
  wrong_thread,               // the management port is bound to another thread
  in_progress,                // single-flight: a growth of this filespace is already running
  retry_conflict,             // the request UUID was seen with a different request
  page_zero_unreadable,       // page zero could not be read or did not decode for this filespace
  page_size_mismatch,         // the environment's page size is not page zero's
  shrink_refused,             // grow_to_total below the current total
  no_change_requested,        // grow_to_total equal to the current total / zero pages
  size_overflow,              // checked arithmetic: pages x page size or the platform file extent
  at_maximum,                 // the policy maximum total would be exceeded
  action_too_large,           // the policy maximum pages per action would be exceeded
  too_many_maps,              // the policy maximum new map pages per growth would be exceeded (the caller splits the growth)
  chain_limit,                // the policy maximum chain length would be exceeded
  index_unavailable,          // the allocation index could not be built
  index_stale,                // the index's total is not page zero's (something else changed page zero)
  host_space_guard,           // the host volume would fall below the policy reserve
  host_space_unobservable,    // the guard is on but the volume's free space could not be read
  // G1
  file_shorter_than_declared, // the file holds fewer bytes than page zero declares: damaged, refused
  size_observation_failed,
  tail_discard_failed,        // the unaccounted tail could not be cut
  tail_sync_failed,
  // G2 extension (reservation first: disk-full surfaces before any map write)
  device_full,                // ENOSPC
  quota_exceeded,             // EDQUOT
  file_size_limit,            // EFBIG
  reservation_unsupported,    // require native reservation, the platform only offered a logical extension
  reservation_failed,
  extend_unsupported,         // the sink cannot extend
  read_only,                  // the device is read-only
  extend_refused,             // any other refusal of the extension seam (see extend_error)
  extend_sync_failed,
  // G3-G5
  map_encode_failed,
  map_write_failed,
  map_sync_failed,
  link_read_failed,
  link_edit_refused,
  link_write_failed,
  link_sync_failed,
  // G6 commit
  page_zero_encode_failed,
  page_zero_commit_failed,    // see body_error; uncertain_effect says whether the page-zero write may have reached the file
  // G7
  publish_failed,             // the file is committed; the index was re-derived from it (see committed)
  // NEW (growth S10, owner 2026-12-04): cooperative cancellation by the agent that runs the operation (L5 deadline monitor, shutdown drain): checked between G2
  // chunks, before G5 and before G6; never after the page-zero write has started. Nothing is published; the file is the old total plus an ignorable tail.
  cancelled,
};
const char* GrowthErrorName(GrowthError error) noexcept;
// "STORAGE.GROWTH.<CAUSE>" (retry_conflict is the catalogued STORAGE.GROWTH.RETRY_CONFLICT); never empty; distinct per value.
const char* GrowthErrorCode(GrowthError error) noexcept;

// PROVISIONAL default policy constants (owner: policy values are DATA; these stand in until the final policy list exists; design 4.3).
// They live HERE, in one place, and the operation takes its policy from the caller.
inline constexpr std::uint64_t kProvisionalGrowthIncrementBytes = 10ull * 1024 * 1024;  // "about 10 MB" (Q3: MiB; provisional)
inline constexpr std::uint64_t kProvisionalGrowthIoChunkBytes = 1ull * 1024 * 1024;
inline constexpr std::uint64_t kProvisionalGrowthMaxMapsPerGrowth = 256;
// The number of pages that gets as close to `target_bytes` as possible without exceeding it (at least 1).
constexpr std::uint64_t GrowthIncrementPagesForBytes(std::uint32_t page_size_bytes, std::uint64_t target_bytes = kProvisionalGrowthIncrementBytes) noexcept {
  const std::uint64_t pages = page_size_bytes ? target_bytes / page_size_bytes : 0;
  return pages ? pages : 1;
}

// Policy VALUES for one growth (all caller-supplied data; 0 = no limit unless stated).
struct GrowthPolicy {
  std::uint64_t max_total_pages = 0;
  std::uint64_t max_pages_per_action = 0;
  std::uint64_t max_maps_per_growth = 0;
  std::uint64_t maximum_chain_pages = 0;
  std::uint64_t io_chunk_bytes = kProvisionalGrowthIoChunkBytes;  // 0 = one chunk; rounded down to whole pages, at least one page
  std::uint64_t device_free_space_reserve_bytes = 0;              // 0 = the host-space guard is off
  bool require_native_reservation = true;
};

enum class GrowthMode : std::uint8_t { by_pages, to_total };
struct GrowthOperationRequest {
  scratchbird::core::platform::Uuid request_uuid;     // also the creator-operation UUID of the map pages it writes
  scratchbird::core::platform::Uuid filespace_uuid;
  GrowthMode mode = GrowthMode::by_pages;
  std::uint64_t value = 0;  // pages to add (by_pages) or the target total (to_total)
};

// Supplies UUIDv7s for the new pages (the engine's issuer in production; a test source in tests).
class GrowthUuidIssuer {
 public:
  virtual ~GrowthUuidIssuer() = default;
  virtual scratchbird::core::platform::Uuid NextUuidV7() = 0;
};

struct GrowthEnvironment {
  scratchbird::storage::disk::CarefulWriteSink* io = nullptr;     // required (a ManagementPort, or a sink wrapping one)
  scratchbird::storage::disk::ManagementPort* port = nullptr;     // set when `io` is or wraps a port: thread check, publication permits, published extent
  AllocationMapIndex* index = nullptr;                            // required; built here if it is not
  AllocationMapBinding binding;                                    // the allocation root; `index` is ignored here
  scratchbird::storage::disk::FilespaceBootstrapBinding bootstrap; // database, filespace, page-size profile
  std::uint32_t page_size_bytes = 0;
  GrowthUuidIssuer* ids = nullptr;                                 // required
  std::string host_path;                                           // the database file's path (host-space guard only; empty = no guard)
  // NEW (growth S10): the cooperative cancel flag of the agent running the operation (null = not cancellable). Not owned; must outlive the call.
  const std::atomic<bool>* cancel = nullptr;
};

struct GrowthOperationResult {
  GrowthError error = GrowthError::request_invalid;
  scratchbird::core::platform::Uuid request_uuid, filespace_uuid;
  // The evidence row (G8) carries these.
  std::uint64_t old_total_pages = 0, new_total_pages = 0, pages_added = 0, bytes_added = 0, map_pages_added = 0;
  std::uint64_t tail_bytes_discarded = 0;
  std::uint64_t file_bytes_before = 0, file_bytes_after = 0;
  std::uint32_t extend_chunks = 0, syncs = 0;
  bool replayed = false;          // the stored outcome of an exact replay
  bool committed = false;         // page zero's total_pages was written (G6)
  bool uncertain_effect = false;  // a write/sync failed at G3-G6 or the page-zero readback differed: re-read page zero + chain before more growth
  bool tail_left = false;         // the file is longer than page zero declares after this call (an ignorable unaccounted tail)
  int native_error = 0;
  scratchbird::storage::disk::CarefulExtendError extend_error = scratchbird::storage::disk::CarefulExtendError::none;
  scratchbird::storage::disk::FilespacePageZeroBodyError body_error = scratchbird::storage::disk::FilespacePageZeroBodyError::none;
  AllocationWriteError publish_error = AllocationWriteError::none;
  bool ok() const noexcept { return error == GrowthError::none; }
};

// One per filespace. Thread-safe: concurrent calls are refused in_progress (single-flight), never queued or blocked.
class NativeFilespaceGrower {
 public:
  explicit NativeFilespaceGrower(GrowthEnvironment environment) : env_(std::move(environment)) {}
  NativeFilespaceGrower(const NativeFilespaceGrower&) = delete;
  NativeFilespaceGrower& operator=(const NativeFilespaceGrower&) = delete;

  GrowthOperationResult Grow(const GrowthOperationRequest& request, const GrowthPolicy& policy) noexcept;
  // The stored outcome of a request UUID seen before (an exact replay returns it from Grow too).
  bool Lookup(const scratchbird::core::platform::Uuid& request_uuid, GrowthOperationResult& out) const;
  std::size_t ledger_size() const;
  static constexpr std::size_t kLedgerCapacity = 1024;  // the oldest outcome is forgotten beyond this (an old replay is then a new request)

 private:
  struct Stored {
    GrowthMode mode;
    std::uint64_t value;
    scratchbird::core::platform::Uuid filespace;
    GrowthOperationResult result;
    std::uint64_t order;
  };
  GrowthOperationResult Execute(const GrowthOperationRequest&, const GrowthPolicy&) noexcept;
  GrowthEnvironment env_;
  mutable std::mutex ledger_mutex_;
  std::map<scratchbird::core::platform::Uuid, Stored> ledger_;
  std::uint64_t order_ = 0;
  bool in_flight_ = false;  // guarded by ledger_mutex_
};

}  // namespace scratchbird::storage::page
