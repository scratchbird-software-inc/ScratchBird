// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "native_filespace_growth.hpp"

#include "allocation_map_inplace_page.hpp"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <new>

namespace scratchbird::storage::page {
namespace disk = scratchbird::storage::disk;
using scratchbird::core::platform::Uuid;
using GE = GrowthError;

const char* GrowthErrorName(GrowthError e) noexcept {
  switch (e) {
    case GE::none: return "none";
    case GE::request_invalid: return "request_invalid";
    case GE::wrong_thread: return "wrong_thread";
    case GE::in_progress: return "in_progress";
    case GE::retry_conflict: return "retry_conflict";
    case GE::page_zero_unreadable: return "page_zero_unreadable";
    case GE::page_size_mismatch: return "page_size_mismatch";
    case GE::shrink_refused: return "shrink_refused";
    case GE::no_change_requested: return "no_change_requested";
    case GE::size_overflow: return "size_overflow";
    case GE::at_maximum: return "at_maximum";
    case GE::action_too_large: return "action_too_large";
    case GE::too_many_maps: return "too_many_maps";
    case GE::chain_limit: return "chain_limit";
    case GE::index_unavailable: return "index_unavailable";
    case GE::index_stale: return "index_stale";
    case GE::host_space_guard: return "host_space_guard";
    case GE::host_space_unobservable: return "host_space_unobservable";
    case GE::file_shorter_than_declared: return "file_shorter_than_declared";
    case GE::size_observation_failed: return "size_observation_failed";
    case GE::tail_discard_failed: return "tail_discard_failed";
    case GE::tail_sync_failed: return "tail_sync_failed";
    case GE::device_full: return "device_full";
    case GE::quota_exceeded: return "quota_exceeded";
    case GE::file_size_limit: return "file_size_limit";
    case GE::reservation_unsupported: return "reservation_unsupported";
    case GE::reservation_failed: return "reservation_failed";
    case GE::extend_unsupported: return "extend_unsupported";
    case GE::read_only: return "read_only";
    case GE::extend_refused: return "extend_refused";
    case GE::extend_sync_failed: return "extend_sync_failed";
    case GE::map_encode_failed: return "map_encode_failed";
    case GE::map_write_failed: return "map_write_failed";
    case GE::map_sync_failed: return "map_sync_failed";
    case GE::link_read_failed: return "link_read_failed";
    case GE::link_edit_refused: return "link_edit_refused";
    case GE::link_write_failed: return "link_write_failed";
    case GE::link_sync_failed: return "link_sync_failed";
    case GE::page_zero_encode_failed: return "page_zero_encode_failed";
    case GE::page_zero_commit_failed: return "page_zero_commit_failed";
    case GE::publish_failed: return "publish_failed";
    case GE::cancelled: return "cancelled";
  }
  return "unknown";
}

const char* GrowthErrorCode(GrowthError e) noexcept {
  switch (e) {
    case GE::none: return "";
    case GE::request_invalid: return "STORAGE.GROWTH.REQUEST_INVALID";
    case GE::wrong_thread: return "STORAGE.GROWTH.WRONG_THREAD";
    case GE::in_progress: return "STORAGE.GROWTH.IN_PROGRESS";
    case GE::retry_conflict: return "STORAGE.GROWTH.RETRY_CONFLICT";
    case GE::page_zero_unreadable: return "STORAGE.GROWTH.PAGE_ZERO_UNREADABLE";
    case GE::page_size_mismatch: return "STORAGE.GROWTH.PAGE_SIZE_MISMATCH";
    case GE::shrink_refused: return "STORAGE.GROWTH.SHRINK_REFUSED";
    case GE::no_change_requested: return "STORAGE.GROWTH.NO_CHANGE_REQUESTED";
    case GE::size_overflow: return "STORAGE.GROWTH.SIZE_OVERFLOW";
    case GE::at_maximum: return "STORAGE.GROWTH.AT_MAXIMUM";
    case GE::action_too_large: return "STORAGE.GROWTH.ACTION_TOO_LARGE";
    case GE::too_many_maps: return "STORAGE.GROWTH.TOO_MANY_MAPS";
    case GE::chain_limit: return "STORAGE.GROWTH.CHAIN_LIMIT";
    case GE::index_unavailable: return "STORAGE.GROWTH.INDEX_UNAVAILABLE";
    case GE::index_stale: return "STORAGE.GROWTH.INDEX_STALE";
    case GE::host_space_guard: return "STORAGE.GROWTH.HOST_SPACE_GUARD";
    case GE::host_space_unobservable: return "STORAGE.GROWTH.HOST_SPACE_UNOBSERVABLE";
    case GE::file_shorter_than_declared: return "STORAGE.GROWTH.FILE_SHORTER_THAN_DECLARED";
    case GE::size_observation_failed: return "STORAGE.GROWTH.SIZE_OBSERVATION_FAILED";
    case GE::tail_discard_failed: return "STORAGE.GROWTH.TAIL_DISCARD_FAILED";
    case GE::tail_sync_failed: return "STORAGE.GROWTH.TAIL_SYNC_FAILED";
    case GE::device_full: return "STORAGE.GROWTH.DEVICE_FULL";
    case GE::quota_exceeded: return "STORAGE.GROWTH.QUOTA_EXCEEDED";
    case GE::file_size_limit: return "STORAGE.GROWTH.FILE_SIZE_LIMIT";
    case GE::reservation_unsupported: return "STORAGE.GROWTH.RESERVATION_UNSUPPORTED";
    case GE::reservation_failed: return "STORAGE.GROWTH.RESERVATION_FAILED";
    case GE::extend_unsupported: return "STORAGE.GROWTH.EXTEND_UNSUPPORTED";
    case GE::read_only: return "STORAGE.GROWTH.READ_ONLY";
    case GE::extend_refused: return "STORAGE.GROWTH.EXTEND_REFUSED";
    case GE::extend_sync_failed: return "STORAGE.GROWTH.EXTEND_SYNC_FAILED";
    case GE::map_encode_failed: return "STORAGE.GROWTH.MAP_ENCODE_FAILED";
    case GE::map_write_failed: return "STORAGE.GROWTH.MAP_WRITE_FAILED";
    case GE::map_sync_failed: return "STORAGE.GROWTH.MAP_SYNC_FAILED";
    case GE::link_read_failed: return "STORAGE.GROWTH.LINK_READ_FAILED";
    case GE::link_edit_refused: return "STORAGE.GROWTH.LINK_EDIT_REFUSED";
    case GE::link_write_failed: return "STORAGE.GROWTH.LINK_WRITE_FAILED";
    case GE::link_sync_failed: return "STORAGE.GROWTH.LINK_SYNC_FAILED";
    case GE::page_zero_encode_failed: return "STORAGE.GROWTH.PAGE_ZERO_ENCODE_FAILED";
    case GE::page_zero_commit_failed: return "STORAGE.GROWTH.PAGE_ZERO_COMMIT_FAILED";
    case GE::publish_failed: return "STORAGE.GROWTH.PUBLISH_FAILED";
    case GE::cancelled: return "STORAGE.GROWTH.CANCELLED";
  }
  return "";
}

bool NativeFilespaceGrower::Lookup(const Uuid& request_uuid, GrowthOperationResult& out) const {
  std::lock_guard lock(ledger_mutex_);
  const auto it = ledger_.find(request_uuid);
  if (it == ledger_.end()) return false;
  out = it->second.result;
  return true;
}

std::size_t NativeFilespaceGrower::ledger_size() const {
  std::lock_guard lock(ledger_mutex_);
  return ledger_.size();
}

GrowthOperationResult NativeFilespaceGrower::Grow(const GrowthOperationRequest& request, const GrowthPolicy& policy) noexcept {
  GrowthOperationResult out;
  out.request_uuid = request.request_uuid;
  out.filespace_uuid = request.filespace_uuid;
  try {
    if (request.request_uuid.is_nil() || request.filespace_uuid.is_nil() || !request.value || !env_.io || !env_.index || !env_.ids ||
        !env_.page_size_bytes || request.filespace_uuid != env_.bootstrap.filespace_uuid) {
      out.error = GE::request_invalid;
      return out;
    }
    if (env_.port && !env_.port->OnOwnerThread()) {
      out.error = GE::wrong_thread;
      return out;
    }
    {  // replay / conflict / single-flight (G0 admission, before any I/O)
      std::lock_guard lock(ledger_mutex_);
      const auto it = ledger_.find(request.request_uuid);
      if (it != ledger_.end()) {
        if (it->second.mode != request.mode || it->second.value != request.value || it->second.filespace != request.filespace_uuid) {
          out.error = GE::retry_conflict;
          return out;
        }
        out = it->second.result;
        out.replayed = true;
        return out;
      }
      if (in_flight_) {
        out.error = GE::in_progress;
        return out;
      }
      in_flight_ = true;
    }
    out = Execute(request, policy);
    {
      std::lock_guard lock(ledger_mutex_);
      in_flight_ = false;
      // A refusal that never read the file (a malformed environment or a wrong thread) is not a stored outcome; every other outcome is.
      if (ledger_.size() >= kLedgerCapacity) {
        auto oldest = ledger_.begin();
        for (auto i = ledger_.begin(); i != ledger_.end(); ++i)
          if (i->second.order < oldest->second.order) oldest = i;
        ledger_.erase(oldest);
      }
      ledger_[request.request_uuid] = Stored{request.mode, request.value, request.filespace_uuid, out, ++order_};
    }
    return out;
  } catch (...) {
    std::lock_guard lock(ledger_mutex_);
    in_flight_ = false;
    out.error = GE::request_invalid;
    return out;
  }
}

namespace {
// Clears the port's publication permits however the operation ends.
struct PermitGuard {
  disk::ManagementPort* port;
  ~PermitGuard() {
    if (port) port->ClearPublicationPermits();
  }
};
}  // namespace

GrowthOperationResult NativeFilespaceGrower::Execute(const GrowthOperationRequest& request, const GrowthPolicy& policy) noexcept {
  GrowthOperationResult out;
  out.request_uuid = request.request_uuid;
  out.filespace_uuid = request.filespace_uuid;
  using Err = disk::CarefulExtendError;
  try {
    auto& io = *env_.io;
    auto& index = *env_.index;
    const std::uint32_t P = env_.page_size_bytes;
    const auto fail = [&](GE e) {
      out.error = e;
      return out;
    };
    PermitGuard permits{env_.port};

    // ---- G0 admission: reads only --------------------------------------------------------------------------------------------------
    const std::size_t region = disk::FilespacePageZeroRegionBytes(P);
    std::vector<disk::byte> before_image(region);
    {
      const auto r = io.ReadAt(0, before_image);
      if (!r.ok() || r.bytes_transferred != region) return fail(GE::page_zero_unreadable);
    }
    const auto decoded = disk::DecodeFilespacePageZero(before_image.data(), before_image.size(), &env_.bootstrap);
    if (!decoded.ok()) return fail(GE::page_zero_unreadable);
    const disk::FilespacePageZero zero = *decoded.record;
    if (zero.bootstrap.page_size_bytes != P) return fail(GE::page_size_mismatch);
    const std::uint64_t T0 = zero.total_pages;
    out.old_total_pages = T0;
    if (env_.port) env_.port->SetPublishedTotalPages(T0);
    std::uint64_t n = 0;
    if (request.mode == GrowthMode::to_total) {
      if (request.value < T0) return fail(GE::shrink_refused);
      if (request.value == T0) return fail(GE::no_change_requested);
      n = request.value - T0;
    } else {
      n = request.value;
    }
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    if (n > kMax - T0) return fail(GE::size_overflow);
    const std::uint64_t T1 = T0 + n;
    if (T1 > kMax / P) return fail(GE::size_overflow);
    if (!disk::CheckFileDeviceExtent(T1 * P, 0).ok()) return fail(GE::size_overflow);
    if (policy.max_total_pages && T1 > policy.max_total_pages) return fail(GE::at_maximum);
    if (policy.max_pages_per_action && n > policy.max_pages_per_action) return fail(GE::action_too_large);
    if (!index.built()) {
      if (index.Build(io, env_.binding) != AllocationWriteError::none) return fail(GE::index_unavailable);
    }
    AllocationIndexMap last;
    std::uint64_t chain_maps = 0;
    if (!index.ChainTail(last, chain_maps)) return fail(GE::index_unavailable);
    if (index.total_pages() != T0) return fail(GE::index_stale);
    const std::uint32_t C = AllocationMapInplaceSlotsPerPage(P);
    if (!C) return fail(GE::map_encode_failed);
    const std::uint64_t E0 = last.first_page + last.slots;
    const std::uint64_t m = T1 > E0 ? (T1 - E0 + C - 1) / C : 0;
    if (policy.max_maps_per_growth && m > policy.max_maps_per_growth) return fail(GE::too_many_maps);
    if (policy.maximum_chain_pages && chain_maps + m > policy.maximum_chain_pages) return fail(GE::chain_limit);
    if (policy.device_free_space_reserve_bytes && !env_.host_path.empty()) {
      std::error_code ec;
      const auto space = std::filesystem::space(env_.host_path, ec);
      if (ec) return fail(GE::host_space_unobservable);
      const std::uint64_t need = n * P;
      if (space.available < need || space.available - need < policy.device_free_space_reserve_bytes) return fail(GE::host_space_guard);
    }
    out.new_total_pages = T1;
    out.pages_added = n;
    out.bytes_added = n * P;
    out.map_pages_added = m;

    // ---- G1 reset any unaccounted tail ---------------------------------------------------------------------------------------------
    const auto size0 = io.ObserveSize();
    if (!size0.ok) return fail(GE::size_observation_failed);
    out.file_bytes_before = out.file_bytes_after = size0.size_bytes;
    if (size0.size_bytes < T0 * P) return fail(GE::file_shorter_than_declared);
    if (size0.size_bytes > T0 * P) {
      const auto cut = io.TruncateTo(T0 * P);
      if (!cut.ok()) {
        out.native_error = cut.native_error;
        out.tail_left = true;
        return fail(cut.error == disk::CarefulTruncateError::port_wrong_thread ? GE::wrong_thread : GE::tail_discard_failed);
      }
      out.tail_bytes_discarded = size0.size_bytes - T0 * P;
      out.file_bytes_after = T0 * P;
      if (!io.Sync().ok()) {
        ++out.syncs;
        return fail(GE::tail_sync_failed);
      }
      ++out.syncs;
    }

    // ---- G2 chunked extension through the seam (native reservation first) ------------------------------------------------------------
    const std::uint64_t chunk_pages = policy.io_chunk_bytes >= P ? policy.io_chunk_bytes / P : 1;
    const auto reservation = policy.require_native_reservation ? disk::CarefulExtendReservation::require_native : disk::CarefulExtendReservation::allow_logical;
    const auto trim_after_failure = [&] {
      const auto now = io.ObserveSize();
      if (now.ok) {
        out.file_bytes_after = now.size_bytes;
        if (now.size_bytes > T0 * P) {
          (void)io.TruncateTo(T0 * P);  // best effort: the tail is harmless either way (R2)
          const auto again = io.ObserveSize();
          if (again.ok) out.file_bytes_after = again.size_bytes;
        }
      }
      out.tail_left = out.file_bytes_after > T0 * P;
    };
    const auto cancelled = [&] { return env_.cancel && env_.cancel->load(std::memory_order_acquire); };
    for (std::uint64_t cur = T0; cur < T1;) {
      if (cancelled()) {  // before any further extension: nothing is published, the tail (if any) is ignorable (R2)
        trim_after_failure();
        return fail(GE::cancelled);
      }
      const std::uint64_t next = cur + std::min<std::uint64_t>(chunk_pages, T1 - cur);
      const auto ext = io.ExtendTo(next * P, reservation);
      ++out.extend_chunks;
      if (!ext.ok()) {
        out.extend_error = ext.error;
        out.native_error = ext.native_error;
        trim_after_failure();
        switch (ext.error) {
          case Err::reservation_no_space: return fail(GE::device_full);
          case Err::reservation_quota_exceeded: return fail(GE::quota_exceeded);
          case Err::reservation_file_too_large: return fail(GE::file_size_limit);
          case Err::reservation_unsupported: return fail(GE::reservation_unsupported);
          case Err::reservation_failed: return fail(GE::reservation_failed);
          case Err::unsupported: return fail(GE::extend_unsupported);
          case Err::read_only: return fail(GE::read_only);
          case Err::size_overflow: return fail(GE::size_overflow);
          case Err::port_wrong_thread: return fail(GE::wrong_thread);
          default: return fail(GE::extend_refused);
        }
      }
      cur = next;
    }
    out.file_bytes_after = T1 * P;
    ++out.syncs;
    if (!io.Sync().ok()) {
      trim_after_failure();
      return fail(GE::extend_sync_failed);
    }

    // ---- G3 new map pages into UNPUBLISHED space (no lock, no index access) -------------------------------------------------------
    const auto map_object = env_.binding.allocation_root.object_uuid;
    std::vector<AppendedMap> appended;
    {
      std::vector<disk::byte> image(P);
      for (std::uint64_t j = 0; j < m; ++j) {
        const std::uint64_t R = E0 + j * C;
        AllocationMapInplaceFormat fmt;
        fmt.header = {P, 3, zero.bootstrap.database_uuid, zero.bootstrap.filespace_uuid, env_.ids->NextUuidV7(), R, 1, 0,
                      zero.bootstrap.page_size_profile_uuid};
        fmt.object_uuid = map_object;
        fmt.sequence = chain_maps + j;
        fmt.first_page = R;
        fmt.slots = C;
        fmt.total_pages = T1;
        fmt.creator_operation_uuid = request.request_uuid;
        if (j + 1 < m) {
          fmt.next_page = R + C;
          fmt.next_generation = 1;
        }
        std::vector<NativeAllocationState> states(C, NativeAllocationState::free);
        states[0] = NativeAllocationState::allocated;
        NativeAllocationRecord record;
        record.page_number = R;
        record.allocation_uuid = env_.ids->NextUuidV7();
        record.page_uuid = fmt.header.page_uuid;
        record.owner_uuid = map_object;
        record.creator_operation_uuid = request.request_uuid;
        record.page_generation = 1;
        record.page_type = 3;
        std::fill(image.begin(), image.end(), disk::byte{0});
        if (EncodeAllocationMapInplacePage(fmt, states, std::span<const NativeAllocationRecord>(&record, 1), image) != NativeAllocationError::none)
          return fail(GE::map_encode_failed);
        const auto w = io.WriteAt(R * P, image);
        if (!w.ok() || w.bytes_transferred != P) {
          out.uncertain_effect = false;  // unpublished space: the file is still valid
          out.tail_left = true;
          return fail(w.error == disk::BoundedIoError::port_wrong_thread ? GE::wrong_thread : GE::map_write_failed);
        }
        appended.push_back({R, 1, R, C, 1});
      }
    }

    // ---- G4 barrier: the maps are durable before anything points to them --------------------------------------------------------------
    if (m) {
      ++out.syncs;
      if (!io.Sync().ok()) {
        out.tail_left = true;
        return fail(GE::map_sync_failed);
      }
    }

    if (cancelled()) {  // before the first write that touches a published page (G5): nothing published, the maps are an ignorable unreferenced tail
      out.tail_left = true;
      return fail(GE::cancelled);
    }
    // ---- G5 link from the last old map: the one write into a PUBLISHED map page, serialized under the allocation mutex ------------
    if (m) {
      bool wrote = false;
      GE failure = GE::none;
      {
        auto window = index.LockAllocation();
        std::vector<disk::byte> image(P);
        const auto r = io.ReadAt(last.page * P, image);
        if (!r.ok() || r.bytes_transferred != P) {
          failure = GE::link_read_failed;
        } else {
          const auto edit = SetAllocationMapInplaceNext(image, E0, 1, T0);
          if (!edit.ok()) {
            failure = GE::link_edit_refused;
          } else if (edit.changed) {
            if (env_.port) env_.port->PermitPublicationWrite(last.page * P + edit.unit_offset, 512);
            const auto w = io.WriteAt(last.page * P + edit.unit_offset, std::span<const disk::byte>(image).subspan(edit.unit_offset, 512));
            if (!w.ok() || w.bytes_transferred != 512) failure = w.error == disk::BoundedIoError::port_wrong_thread ? GE::wrong_thread : GE::link_write_failed;
            else wrote = true;
          }
        }
      }  // the allocation mutex is released before any sync
      if (failure != GE::none) {
        out.tail_left = true;
        out.uncertain_effect = failure == GE::link_write_failed;
        return fail(failure);
      }
      // The permit stays live until the barrier sync after the write has returned: a buffering sink above the port (the unsynced-subset test sink)
      // only passes the write down at that sync, and the port must still accept the announced unit then.
      if (wrote) {
        ++out.syncs;
        if (!io.Sync().ok()) {
          out.tail_left = true;
          out.uncertain_effect = true;
          return fail(GE::link_sync_failed);
        }
      }
      if (env_.port) env_.port->ClearPublicationPermits();
    }

    if (cancelled()) {  // the last point: after G6 starts the growth completes (a link written above stays unpublished and ignorable)
      out.tail_left = true;
      return fail(GE::cancelled);
    }
    // ---- G6 COMMIT: the existing 384-byte page-zero growth body write (the write under the allocation mutex, its sync and readback outside) --
    disk::FilespacePageZero after = zero;
    after.total_pages = T1;
    after.page_generation += 1;
    after.root_set_generation += 1;
    {
      const std::uint64_t free_now = index.free_count();
      after.free_pages = free_now + n - m;  // a non-authoritative HINT (owner Q5): free at this publication
    }
    const auto after_encoded = disk::EncodeFilespacePageZero(after);
    if (!after_encoded.ok()) return fail(GE::page_zero_encode_failed);
    if (env_.port)
      env_.port->PermitPublicationWrite(disk::kFilespacePageZeroGrowthBodyOffset, disk::kFilespacePageZeroGrowthBodyBytes);
    const auto body = disk::WriteFilespacePageZeroGrowthBodyThroughSink(io, env_.bootstrap, before_image, *after_encoded.bytes, 4 * region,
                                                                        [&index] { return index.LockAllocation(); });
    if (env_.port) env_.port->ClearPublicationPermits();
    ++out.syncs;
    if (!body.ok()) {
      out.body_error = body.error;
      out.uncertain_effect = body.write_attempted;  // once the 384-byte write was issued the call cannot know whether it landed: uncertain, whatever failed after it
      out.tail_left = true;
      return fail(GE::page_zero_commit_failed);
    }
    out.committed = true;
    if (env_.port) env_.port->SetPublishedTotalPages(T1);

    // ---- G7 publish in memory (short, under the allocation mutex) ----------------------------------------------------------------------
    const auto published = index.PublishGrowth(T1, appended);
    out.file_bytes_after = T1 * P;
    {
      const auto now = io.ObserveSize();
      if (now.ok) out.file_bytes_after = now.size_bytes;
      out.tail_left = out.file_bytes_after > T1 * P;
    }
    if (published != AllocationWriteError::none) {
      out.publish_error = published;
      index.Reset();  // the file is the truth: re-derive the cache from it
      (void)index.Build(io, env_.binding);
      return fail(GE::publish_failed);
    }
    out.error = GE::none;
    return out;
  } catch (const std::bad_alloc&) {
    out.error = GE::request_invalid;
    return out;
  } catch (...) {
    out.error = GE::request_invalid;
    return out;
  }
}

}  // namespace scratchbird::storage::page
