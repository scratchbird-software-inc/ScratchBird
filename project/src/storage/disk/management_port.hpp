// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "careful_write.hpp"
#include "disk_device.hpp"

#include <atomic>
#include <array>
#include <mutex>
#include <optional>
#include <thread>

namespace scratchbird::storage::disk {

// SEARCH_KEY: SB_MANAGEMENT_PORT (native file growth step S4; owner decisions 1-2, 2026-12-03; design 2027-01-22-growth-s1-s3/design-addendum-threading.md).
//
// The THREAD-AFFINE MANAGEMENT PORT: the I/O seam of the engine's management thread (growth now; sweep and GC later). WHY: the loop's hosted writer
// Operation is thread-affine to the loop thread and terminates the process on a wrong-thread use, and only one exists, so a management thread cannot
// use it; and the engine's user I/O device serializes every call under its operation mutex, so a posix_fallocate chunk issued through it would make
// user work wait. The port therefore has
//   - its OWN descriptor: a FileDevice opened by FileDevice::OpenManagementDuplicate (a dup of the native owner's flocked descriptor: the same open
//     file description and so the same data-file flock, not a second owner) with its OWN operation mutex;
//   - THREAD AFFINITY: bound to the thread that opened it; every call from another thread is refused with a typed result
//     (BoundedIoError::port_wrong_thread / CarefulTruncateError::port_wrong_thread), never a termination;
//   - a WRITE BOUND: it may write only offsets >= the PUBLISHED total (page zero's total_pages times the page size: bytes no reader looks at)
//     plus the PUBLICATION UNITS the growth operation announces with PermitPublicationWrite (the one 512-byte `next` link unit of the last old map
//     and the 384-byte page-zero body). Any other write is refused (port_range_refused) with no I/O. It never shrinks below the published size.
// Reads are unbounded (a read never changes anything). The port implements CarefulWriteSink so the growth operation and the test sinks (crash,
// unsynced) compose with it.
//
// Lifetime: Open on the management thread, close it on the same thread BEFORE the owner device closes (the flock outlives the last descriptor).
// SEARCH_KEY: SB_MANAGEMENT_PORT_WRITE_SCOPE (durable writers P2, owner 2026-12-04; design-writer-threading.md 3). The port's write bound admits
// offsets above the published total and the announced publication units. A WRITE SCOPE additionally admits extents a management writer OWNS below
// the published total: the audit chain's tail page and prepared spare page, and the allocation-map pages its system-owned page allocation updates.
// Everything else stays refused (port_range_refused), so a management thread still cannot touch user data, the transaction inventory, the ledger or
// page zero. The scope is consulted on the port's owner thread with no I/O inside; it must be thread-safe and must outlive the port's use of it.
class ManagementWriteScope {
 public:
  virtual ~ManagementWriteScope() = default;
  virtual bool PermitsWrite(std::uint64_t offset, std::uint64_t length) const noexcept = 0;
};

class ManagementPort final : public CarefulWriteSink {
 public:
  using BoundedIoResult = scratchbird::storage::disk::BoundedIoResult;
  using byte = scratchbird::core::platform::byte;
  using u32 = scratchbird::core::platform::u32;
  using u64 = scratchbird::core::platform::u64;

  ManagementPort() = default;
  ManagementPort(const ManagementPort&) = delete;
  ManagementPort& operator=(const ManagementPort&) = delete;
  ~ManagementPort() override;

  // Binds the calling thread. `published_total_pages` is the filespace's current page-zero total_pages.
  IoResult Open(const FileDevice& owner, u32 page_size_bytes, u64 published_total_pages);
  // NEW (growth S10): the production form: the management thread's OWN descriptor straight from the native route owner's lease (FileDevice::
  // OpenManagementDuplicateFromLease), no intermediate owner device. Same binding, bound and lifetime rules as above.
  IoResult Open(const std::shared_ptr<RouteOwnershipLease>& owner_lease, std::string database_path, u32 page_size_bytes, u64 published_total_pages);
  IoResult Close();
  bool is_open() const noexcept { return open_.load(std::memory_order_acquire); }
  bool OnOwnerThread() const noexcept { return is_open() && owner_thread_ == std::this_thread::get_id(); }

  // The published extent (raised by the growth operation after its commit; never lowered).
  void SetPublishedTotalPages(u64 pages) noexcept;
  u64 published_total_pages() const noexcept { return published_total_pages_.load(std::memory_order_acquire); }
  // The publication units (offset and length of a write the port must accept below the published extent). At most kMaxPermits at once.
  static constexpr std::size_t kMaxPermits = 4;
  bool PermitPublicationWrite(u64 offset, u64 length) noexcept;
  void ClearPublicationPermits() noexcept;
  // Install (or remove with nullptr) a write scope; at most kMaxScopes at once. Not owned.
  static constexpr std::size_t kMaxScopes = 4;
  bool AddWriteScope(const ManagementWriteScope* scope) noexcept;
  void ClearWriteScopes() noexcept;

  BoundedIoResult WriteAt(u64 offset, std::span<const byte> bytes) override;
  BoundedIoResult ReadAt(u64 offset, std::span<byte> bytes) override;
  BoundedIoResult Sync() override;
  bool forced_ordered() const noexcept override { return sink_ ? sink_->forced_ordered() : false; }
  CarefulExtendResult ExtendTo(u64 new_size_bytes, CarefulExtendReservation reservation) noexcept override;
  CarefulSizeResult ObserveSize() noexcept override;
  CarefulTruncateResult TruncateTo(u64 new_size_bytes) noexcept override;

  // Counters (relaxed; for the tests and the metric rows of the agent).
  u64 refused_wrong_thread() const noexcept { return refused_wrong_thread_.load(std::memory_order_relaxed); }
  u64 refused_range() const noexcept { return refused_range_.load(std::memory_order_relaxed); }
  u64 last_refused_length() const noexcept { return last_refused_length_.load(std::memory_order_relaxed); }
  u64 last_refused_offset() const noexcept { return last_refused_offset_.load(std::memory_order_relaxed); }
  u64 writes() const noexcept { return writes_.load(std::memory_order_relaxed); }
  // The port's own device (its own operation mutex). Test/diagnostic access only.
  FileDevice& device() noexcept { return device_; }

 private:
  bool PermittedLocked(u64 offset, u64 length) const noexcept;
  FileDevice device_;
  std::optional<FileDeviceCarefulWriteSink> sink_;
  std::atomic<bool> open_{false};
  std::thread::id owner_thread_;
  u32 page_size_ = 0;
  std::atomic<u64> published_total_pages_{0};
  mutable std::mutex permit_mutex_;
  std::array<std::pair<u64, u64>, kMaxPermits> permits_{};
  std::size_t permit_count_ = 0;
  std::array<const ManagementWriteScope*, kMaxScopes> scopes_{};
  std::size_t scope_count_ = 0;
  std::atomic<u64> refused_wrong_thread_{0}, refused_range_{0}, writes_{0}, last_refused_offset_{0}, last_refused_length_{0};
};

}  // namespace scratchbird::storage::disk
