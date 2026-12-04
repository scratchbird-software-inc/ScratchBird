// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "page_header.hpp"
#include "route_ownership_lease.hpp"
#include "runtime_platform.hpp"

#include <memory>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <array>

namespace scratchbird::storage::database { class NativeOwnedCheckpointSource; class NativeOwnedCheckpointWriter; }

namespace scratchbird::storage::disk {

class RouteOwnershipLease;

using scratchbird::core::platform::DiagnosticRecord;
using scratchbird::core::platform::Status;
using scratchbird::core::platform::Subsystem;
using scratchbird::core::platform::u32;
using scratchbird::core::platform::u64;
using scratchbird::core::platform::usize;

enum class FileOpenMode {
  open_existing,
  open_existing_read_only,
  create_new,
  create_or_truncate
};

enum class DiskAccessMode {
  read_write,
  read_only
};

enum class DiskFsyncPolicy {
  never,
  after_mutation,
  always
};

enum class DiskChecksumPolicy {
  accept_declared,
  require_supported,
  require_valid
};

enum class UnknownPagePolicy {
  reject_all,
  allow_unknown_safe_read_only,
  reject_cluster_pages_until_mapping_available,
  allow_encrypted_opaque_read_only
};

struct DeviceCapabilities {
  bool read_at = true;
  bool write_at = true;
  bool sync = true;
  bool size_query = true;
  bool extent_preallocation = false;
  bool sparse = false;
  bool direct_io = false;
  usize natural_alignment = 1;
};

struct DiskDevicePolicy {
  u32 page_size = 0;
  DiskAccessMode access_mode = DiskAccessMode::read_write;
  DiskFsyncPolicy fsync_policy = DiskFsyncPolicy::after_mutation;
  DiskChecksumPolicy checksum_policy = DiskChecksumPolicy::require_valid;
  UnknownPagePolicy unknown_page_policy = UnknownPagePolicy::reject_all;
  bool require_open_device = true;
  bool require_size_alignment = true;
};

struct DiskHealthSnapshot {
  bool opened = false;
  bool read_only = false;
  bool file_present = false;
  bool size_query_ok = false;
  bool size_aligned = false;
  bool can_read = false;
  bool can_write = false;
  bool can_sync = false;
  u64 size_bytes = 0;
  u32 page_size = 0;
  std::string health = "unknown";
};

struct IoResult {
  Status status;
  usize bytes_transferred = 0;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

// Fixed receipt for admitted compound operations. No diagnostic rendering,
// heap allocation, telemetry publication or ownership claims during I/O.
enum class BoundedIoOperation { read, write, sync, size };
enum class BoundedIoError {
  none, not_open, null_buffer, read_only, offset_overflow, count_overflow,
  extent_overflow, native_failure, short_transfer, invalid_size,
  // NEW (growth S4, owner 2026-12-03): a management port refused the call before any I/O, one cause each (never a termination).
  port_wrong_thread, port_range_refused, port_closed
};
struct BoundedIoResult {
  BoundedIoOperation operation = BoundedIoOperation::read;
  BoundedIoError error = BoundedIoError::none;
  u64 offset = 0;
  usize requested_bytes = 0, bytes_transferred = 0;
  u64 size_bytes = 0;
  u32 native_error = 0;
  bool native_attempted = false;
  bool synchronized = false;
  bool read_only_noop = false;
  bool ok() const noexcept { return error == BoundedIoError::none; }
};
// Fixed status projection only; the precise native cause remains in the receipt.
inline Status BoundedIoStatus(const BoundedIoResult& result) noexcept {
  using namespace scratchbird::core::platform;
  return {result.ok()?StatusCode::ok:StatusCode::platform_required_feature_missing,
          result.ok()?Severity::info:Severity::error,Subsystem::storage_disk};
}
// Render only after releasing ALL enclosing device/source guards. The path is
// diagnostic data supplied by the owner, never a resource identity. Does not
// publish metrics (the originating batch already owns those observations).
IoResult RenderBoundedIoResult(const BoundedIoResult&, const std::string& path);
// Pure fixed validation for codecs; no I/O, locks or diagnostic allocations.
BoundedIoError CheckFileDeviceExtentNative(u64 offset, usize bytes) noexcept;

struct CheckedFileExtentResult {
  Status status;
  u64 offset = 0;
  usize bytes = 0;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

struct SizeResult {
  Status status;
  u64 size_bytes = 0;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

struct CapabilityResult {
  Status status;
  DeviceCapabilities capabilities;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

struct PreallocateExtentResult {
  Status status;
  u64 offset = 0;
  u64 bytes = 0;
  std::string strategy;
  std::string fallback_reason;
  bool platform_preallocation_attempted = false;
  bool platform_preallocation_succeeded = false;
  bool fallback_extension_used = false;
  // Logical coverage is not evidence of reserved physical blocks or durability.
  // Native effects remain visible even when a later observation fails.
  bool logical_extent_available = false;
  bool logical_size_extended = false;
  // NEW (growth S1): the OS error number of a failed platform reservation (POSIX: the posix_fallocate return code, e.g. ENOSPC, EDQUOT,
  // EFBIG); 0 when none or not reported (Windows).
  int native_error = 0;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok() &&
           (logical_extent_available || bytes == 0);
  }
};

// NEW (growth S4): the result of FileDevice::ShrinkTo (the owning growth operation discarding its own unaccounted tail; never a data shrink).
struct ShrinkToResult {
  bool ok = false;
  bool not_open = false, read_only = false, would_grow = false, size_unobservable = false, unsupported_platform = false;
  int native_error = 0;
  u64 size_before = 0, size_after = 0;
};

struct DiskHealthResult {
  Status status;
  DiskHealthSnapshot snapshot;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

struct DiskPageHeaderResult {
  Status status;
  SerializedPageHeader serialized{};
  PageClassification classification;
  DiagnosticRecord diagnostic;

  bool ok() const {
    return status.ok();
  }
};

// SEARCH_KEY: SB_FILE_DEVICE_PATH_OPEN_OBSERVATION (register C9/C15)
// Successful FileDevice::Open calls in this process, split by whether this
// process already holds the route for that path. Under the single-owner model
// the owning process's threads should use its open device, so opens counted
// with a route owner are the path re-opens the C9 conversion removes; opens
// without one (CREATE DATABASE, pre-owner verification, other tools) are
// legitimate. Monotonic, process-wide, read-only; an instrument, not authority.
struct FileDevicePathOpenObservation {
  u64 opens_without_route_owner = 0;
  u64 opens_with_route_owner = 0;
  // Devices served from the route owner's open descriptor (OpenServed); these
  // are not path opens.
  u64 served_opens = 0;
};
FileDevicePathOpenObservation ObserveFileDevicePathOpens() noexcept;

class FileDevice {
  struct MetricContext;
 public:
  FileDevice();
  FileDevice(const FileDevice&) = delete;
  FileDevice& operator=(const FileDevice&) = delete;
  ~FileDevice();

  // SEARCH_KEY: SB_NATIVE_DATA_FILE_OWNERSHIP (slice step S1, owner 2026-11-13)
  // `ownership` is the caller's explicit choice; the default keeps the legacy
  // behaviour byte-for-byte (Q93). native_data_file (native create, offline
  // native tools): no <path>.sb.owner.lock is created, no route lock file is
  // probed and no in-process owner is borrowed. The device is an independent
  // exclusive owner through flock(LOCK_EX|LOCK_NB) on its own data descriptor,
  // taken before any read, write or truncate; it is refused while any other
  // open file description holds that lock, in this process (FINDING-17) or
  // another. An in-process owner's threads use OpenServed instead.
  // Not yet implemented on Windows (refused; see SB_WINDOWS_OWNER_LOCK_FILE_RETAINED).
  IoResult Open(std::string path, FileOpenMode mode,
                DatabaseFileOwnership ownership = DatabaseFileOwnership::legacy_lock_files);
  // SEARCH_KEY: SB_ROUTE_OWNER_SERVED_DEVICE (register C9)
  // A device for one of the route owner's own threads: duplicates the owner's
  // open descriptor instead of opening the path. It holds a counted borrow of
  // the lease (so withdrawal and the native source transition drain it, as for
  // a path-opened borrower) and the same per-path storage guard a path open
  // takes, for the device lifetime, so in-process serialization is unchanged.
  // Only open_existing (needs a writable owner) and open_existing_read_only.
  // database_path must name the owner's data file; it is checked by identity
  // and used as the serialization key and diagnostic, never reopened.
  IoResult OpenServed(const std::shared_ptr<RouteOwnershipLease>& owner,
                      std::string database_path,
                      FileOpenMode mode);
  IoResult Close();
  // SEARCH_KEY: SB_NATIVE_CREATE_EMPTY_FILE_UNLINK (owner Q108 = 1,
  // 2026-11-13). For a native create that refuses after its O_EXCL open: while
  // this device still holds the data-file flock (native_data_file_owner), and
  // only if our descriptor's file is still 0 bytes AND the path still names
  // that same file (st_dev/st_ino of the path equal our descriptor's), unlink
  // the path, then close (closing releases the flock). Anything else unlinks
  // nothing: a non-empty file, a path that now names another file or nothing,
  // a device not opened for native ownership. Either way the device is closed
  // when this returns. POSIX only; refused (nothing unlinked) on Windows.
  enum class EmptyNativeCreateRemoval {
    removed, not_owner, not_empty, path_replaced, inspect_failed, unlink_failed,
    // Q140 (below) only:
    removed_page_zero_blank,  // non-empty, page zero all zero bytes: removed
    page_zero_not_blank       // page zero has a non-zero byte: left alone
  };
  EmptyNativeCreateRemoval RemoveAndCloseIfStillEmptyNativeCreate() noexcept;
  // SEARCH_KEY: SB_NATIVE_CREATE_PARTIAL_FILE_UNLINK (owner Q140 = 1,
  // 2026-11-14). For a native create whose write failed part-way after the
  // O_EXCL open, when the CALLER knows its write never issued the page-zero
  // image write (page zero is written last; NativeCreationWriteProgress::
  // page_zero_never_issued). The same checks as the Q108 removal above
  // (native data-file owner, flock held, the path's st_dev/st_ino equal our
  // descriptor's), except that a non-empty file is removed too, provided the
  // first min(file size, page_size_bytes) bytes, read under the flock through
  // our own descriptor, are all zero: page zero was never written. The
  // create's zero fill writes page zero as zeros first, so a blank page zero
  // is what our own partial write leaves; any non-zero byte there
  // (page_zero_not_blank) leaves the file alone. An empty file is removed as
  // by Q108 (removed). The device is closed when this returns.
  // page_size_bytes 0 refuses (not_owner, nothing unlinked).
  EmptyNativeCreateRemoval RemoveAndCloseNativeCreateWithBlankPageZero(u64 page_size_bytes) noexcept;
  IoResult ReadAt(u64 offset, void* buffer, usize bytes);
  // Declare before ALL enclosing device/source guards; device outlives batch.
  // Fixed receipts include partial effects and numeric native errors. Captured
  // metrics, including refusals, publish only at batch destruction after unlock.
  // Overflow loses observations, never physical effects; loss is counted.
  class BoundedIoBatch {
   public:
    explicit BoundedIoBatch(FileDevice& device) noexcept : device_(device) {}
    BoundedIoBatch(const BoundedIoBatch&) = delete;
    BoundedIoBatch& operator=(const BoundedIoBatch&) = delete;
    ~BoundedIoBatch();
    const FileDevice& device() const noexcept { return device_; }
    BoundedIoResult ReadAt(u64 offset, void* buffer, usize bytes);
    BoundedIoResult WriteAt(u64 offset, const void* buffer, usize bytes);
    BoundedIoResult Sync();
    BoundedIoResult Size();
   private:
    struct Sample {
      std::shared_ptr<const MetricContext> context;
      BoundedIoResult receipt;
      double micros = 0;
      bool opened = false;
    };
    BoundedIoResult Run(BoundedIoOperation, u64, void*, const void*, usize);
    FileDevice& device_;
    std::array<Sample,16> samples_{};
    usize count_ = 0;
  };
  // Fixed stack capture for compound readers. Declare BEFORE the operation
  // guard, and never enter with an already held device guard: destruction
  // publishes the retained observations only after the compound fence unlocks.
  // The device must outlive the batch. No detached work or registry authority.
  class ReadLatencyBatch {
   public:
    explicit ReadLatencyBatch(FileDevice& device) noexcept : device_(device),bounded_(device) {}
    ReadLatencyBatch(const ReadLatencyBatch&) = delete;
    ReadLatencyBatch& operator=(const ReadLatencyBatch&) = delete;
    ~ReadLatencyBatch();
    // Immutable observation-route binding, never storage permission.
    const FileDevice& device() const noexcept { return device_; }
    IoResult ReadAt(u64 offset, void* buffer, usize bytes);
    // Guarded native consumers retain fixed causes, including error/partial
    // effects, and render diagnostics only after the owning source unlocks.
    BoundedIoResult ReadAtBounded(u64 offset, void* buffer, usize bytes) {
      return bounded_.ReadAt(offset,buffer,bytes);
    }
    BoundedIoResult SizeBounded() { return bounded_.Size(); }
   private:
    friend class FileDevice;
    struct Sample {
      std::shared_ptr<const MetricContext> context;
      double micros = 0;
      bool opened = false;
    };
    FileDevice& device_;
    BoundedIoBatch bounded_;
    std::array<Sample,16> samples_{};
    usize count_ = 0;
  };
  // Same lifetime rule as ReadLatencyBatch: declare before ALL enclosing
  // operation/source guards. Capture only; telemetry publishes after unlock.
  // Physical validation/effects and error diagnostics are unchanged.
  class WriteLatencyBatch {
   public:
    explicit WriteLatencyBatch(FileDevice& device) noexcept : device_(device) {}
    WriteLatencyBatch(const WriteLatencyBatch&) = delete;
    WriteLatencyBatch& operator=(const WriteLatencyBatch&) = delete;
    ~WriteLatencyBatch();
    const FileDevice& device() const noexcept {return device_;}
    IoResult WriteAt(u64 offset,const void* buffer,usize bytes);
    IoResult Sync();
   private:
    friend class FileDevice;
    struct Sample {
      std::shared_ptr<const MetricContext> context;
      double micros=0;
      const char* result="ok";
      bool sync=false,opened=false;
    };
    FileDevice& device_;
    std::array<Sample,16> samples_{};
    usize count_=0;
  };
  IoResult WriteAt(u64 offset, const void* buffer, usize bytes);
  PreallocateExtentResult PreallocateExtent(u64 offset, u64 bytes);
  // NEW (growth S4, design G1/G2 cleanup): cut the file back to `size_bytes` (<= its current size). Used only by the growth operation to discard
  // the unaccounted tail it owns (bytes no structure references) and to trim its own failed extension; never reached by a data path.
  ShrinkToResult ShrinkTo(u64 size_bytes) noexcept;
  // NEW (growth S4, owner 2026-12-03 decisions 1-2): a device on its OWN descriptor (a dup of the native owner's flocked descriptor: the same open
  // file description, so the data-file flock is shared and this is not a second owner) with its OWN operation mutex, so a management thread's
  // reservation or sync never holds the user I/O device's mutex. The owner must be open and writable (a path-opened native owner, or the hosted primary device, a dup of the route
  // lease's descriptor); this device must be closed. Close this device BEFORE the owner (the flock is released when the last descriptor closes). POSIX only.
  IoResult OpenManagementDuplicate(const FileDevice& owner);
  // NEW (growth S10, owner decisions 1-2, 2026-12-03/04; SEARCH_KEY SB_MANAGEMENT_DUPLICATE_FROM_LEASE): the same device, obtained by a MANAGEMENT THREAD of the owning
  // process straight from the NATIVE route owner's storage lease (a dup of its retained WRITE descriptor: the same open file description and so the data-file flock,
  // not a second owner), with its OWN operation mutex. WHY: OpenServed refuses a writable open of a native lease (S3c: writes go through the loop's custody operation
  // and a reader must never wait on a writer), and the hosted primary device lives on the loop thread; a growth agent's own thread therefore had no way to a
  // writable descriptor of its own. This is the sanctioned one, for management work only (growth now; sweep/GC later): it is bounded by the ManagementPort
  // (published-extent write bound, thread affinity) and takes no path guard and no counted borrow (an uncounted pin keeps the lease alive). The lease must be a
  // native data-file lease of this process opened read_write. Close the device BEFORE the lease's owner closes. POSIX only.
  IoResult OpenManagementDuplicateFromLease(const std::shared_ptr<RouteOwnershipLease>& owner, std::string database_path);
  IoResult Sync();
  // Observation loss is not a physical I/O error. These lifetime counters
  // expose incomplete latency telemetry without allocating or recursing into
  // the metric registry. They deliberately survive Close/Open on this object.
  u64 rejected_io_latency_observations() const noexcept {return rejected_io_latency_.load(std::memory_order_relaxed);}
  u64 failed_io_latency_observations() const noexcept {return failed_io_latency_.load(std::memory_order_relaxed);}
  void SetMetricContext(scratchbird::core::platform::Uuid database_uuid,
                        scratchbird::core::platform::Uuid filespace_uuid,
                        scratchbird::core::platform::Uuid node_uuid,
                        std::string filespace_role,
                        std::string device_class);
  SizeResult Size() const;
  CapabilityResult Capabilities() const;

  bool is_open() const;
  bool read_only() const;
  // SB_NATIVE_DATA_FILE_OWNERSHIP: true only while this device was opened by
  // Open(..., DatabaseFileOwnership::native_data_file) and holds that file by
  // its own data-file flock (never for a served or legacy-opened device). The
  // native creation entry points require it, so no native file can be built on
  // a device that made an .sb.owner.lock (owner 2026-11-13).
  bool native_data_file_owner() const noexcept { return native_data_file_owner_; }
  // SEARCH_KEY: SB_CAREFUL_WRITE_PRECEDENCE
  // True only while the open writable descriptor carries a forced-write flag
  // (POSIX O_DSYNC or O_SYNC, read back from the descriptor itself; Windows
  // FILE_FLAG_WRITE_THROUGH as requested at open), so each WriteAt is durable
  // on return and issue order is durable order. Recorded wherever a descriptor
  // is bound and cleared when it is released. Read-only devices report false.
  bool forced_ordered_writes() const noexcept {
    return forced_ordered_writes_.load(std::memory_order_acquire);
  }
  // Borrowed metadata: retain AcquireOperationGuard while using this reference
  // if another thread may open/close the device. It is not a resource identity.
  const std::string& path() const;

  // Serializes compound operations on this retained device. Recursive so an
  // owning operation can call native readers/publishers under the same guard.
  std::unique_lock<std::recursive_mutex> AcquireOperationGuard() const {
    return std::unique_lock<std::recursive_mutex>(operation_mutex_);
  }

 private:
  // Q108 / Q140 body (SB_NATIVE_CREATE_EMPTY_FILE_UNLINK, SB_NATIVE_CREATE_PARTIAL_FILE_UNLINK).
  EmptyNativeCreateRemoval RemoveAndCloseNativeCreateImpl(u64 page_size_bytes, bool blank_page_zero_allowed) noexcept;
  friend class scratchbird::storage::database::NativeOwnedCheckpointSource;
  friend class scratchbird::storage::database::NativeOwnedCheckpointWriter;
  friend class RouteSourceTransition;
  enum class NativeWriterCloseDisposition {not_present,released,retained,released_after_error,indeterminate_quarantined};
  struct NativeWriterHandleClose {
    NativeWriterCloseDisposition disposition=NativeWriterCloseDisposition::not_present;
    u32 native_error=0;
    bool attempted=false;
  };
  struct NativeWriterDeviceClose {NativeWriterHandleClose data,ownership;};
  // Only the exclusive native writer, after its separately recorded Sync.
  // No implicit synchronization or diagnostic/metric allocation. Linux late
  // close errors retire the descriptor: retry must NEVER target a reused FD.
  NativeWriterDeviceClose CloseNativeWriterWithoutSync();
  // Only the native source factory may detach the path serialization guard,
  // while it transfers exclusive ownership of independently OS-locked handles.
  bool CanAdoptIndependentSource() const noexcept;
  // Actual child-only source retirement; caller abandons inherited mutex state.
  bool AbandonInheritedSource() noexcept;
  static u64 SourceOwnershipProcessId() noexcept;
  u64 open_process_id_ = 0;
  std::thread::id open_thread_id_;
  enum class LatencyOperation { read, write, sync };
  void ObserveIoLatency(LatencyOperation, double micros, const char* result) noexcept;
  void PublishIoLatency(LatencyOperation, double micros, const char* result,
                        const std::shared_ptr<const MetricContext>&, bool opened) noexcept;
  IoResult ReadAtImpl(u64 offset, void* buffer, usize bytes, ReadLatencyBatch*);
  IoResult WriteAtImpl(u64 offset,const void* buffer,usize bytes,WriteLatencyBatch*);
  IoResult SyncImpl(WriteLatencyBatch*);
  void CaptureWriteLatency(WriteLatencyBatch*,bool sync,double micros,const char* result) noexcept;
  std::atomic<u64> rejected_io_latency_{0}, failed_io_latency_{0};
  mutable std::recursive_mutex operation_mutex_;
  IoResult MakeIoError(std::string diagnostic_code,
                       std::string message_key,
                       std::string detail = {},
                       usize bytes_transferred = 0) const;

  std::string path_;
  std::string owner_lock_path_;
  std::shared_ptr<const MetricContext> metric_context_;
  std::string metric_device_class_;
  DeviceCapabilities capabilities_;
  bool read_only_ = false;
  std::atomic<bool> forced_ordered_writes_{false};
  bool owner_lock_held_ = false;
  bool owner_lock_exclusive_ = false;
  bool native_data_file_owner_ = false;
  std::shared_ptr<RouteOwnershipLease> route_owner_lease_;
  std::unique_lock<std::recursive_mutex> route_owner_storage_guard_;
#ifdef _WIN32
  void* file_handle_ = nullptr;
  void* owner_lock_handle_ = nullptr;
#else
  int file_fd_ = -1;
  int owner_lock_fd_ = -1;
#endif
};

const char* DiskAccessModeName(DiskAccessMode mode);
const char* DiskFsyncPolicyName(DiskFsyncPolicy policy);
const char* DiskChecksumPolicyName(DiskChecksumPolicy policy);
const char* UnknownPagePolicyName(UnknownPagePolicy policy);
CheckedFileExtentResult CheckFileDeviceExtent(u64 offset, usize bytes);
CheckedFileExtentResult CheckDevicePageOffset(u32 page_size,
                                              u64 page_number,
                                              u64 in_page_offset = 0);
DiskHealthResult CheckDiskDeviceHealth(const FileDevice& device,
                                       const DiskDevicePolicy& policy);
IoResult SyncFileDeviceWithPolicy(FileDevice* device,
                                  const DiskDevicePolicy& policy);
IoResult SyncFilesystemPath(const std::string& path, bool writable);
IoResult SyncParentDirectoryPath(const std::string& path);

// SEARCH_KEY: SB_TEST_DEVICE_WRITE_FAULT
// Test-only. While armed, every write and sync through a FileDevice open on
// the armed file fails as a native I/O error, whether the device opened the
// path or was served from the route owner's descriptor. A permission change on
// the path cannot fault a descriptor that is already open, so this is how a
// test makes the owner's own write fail. Compiled in only with
// SCRATCHBIRD_ENABLE_TEST_DEVICE_WRITE_FAULTS (SB_ENABLE_TEST_DEVICE_WRITE_FAULTS,
// on by default in test builds); otherwise Arm returns false and no I/O is
// checked. One file at a time; Disarm clears it.
bool ArmTestDeviceWriteFault(const std::string& path);
void DisarmTestDeviceWriteFault();

// SEARCH_KEY: SB_WINDOWS_OWNER_LOCK_FILE_RETAINED -- POSIX only. Windows still
// keeps the owner lock files on close; the Windows team owns that path.
#ifndef _WIN32
// SEARCH_KEY: SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE
// Owner direction 2026-10-30: the `<database>.sb.owner.lock` file is removed
// when its owner closes. Removal is safe only if EVERY opener of that path uses
// this pair, because an opener can hold a descriptor on a file that has since
// been unlinked:
//  - acquire locks the file, then requires that the path still names the
//    locked inode; otherwise it releases it and retries;
//  - release unlinks the path while still holding the lock, and only if the
//    path still names the held inode, then closes.
// A crash still leaves the file behind. That is harmless: the next owner
// locks and reuses it, and removes it on its own close.
// SB_NATIVE_DATA_FILE_OWNERSHIP (owner 2026-11-13, slice step S1): the native
// path never calls this pair -- it creates no lock file at all; the data-file
// flock is its only authority. The pair stays for the legacy path until the
// production cut (Q93) and is deleted then.
struct OwnerLockFileAcquireResult {
  int fd = -1;
  bool held_by_other = false;
  int error = 0;
  bool ok() const noexcept { return fd >= 0; }
};
OwnerLockFileAcquireResult AcquireRemovableOwnerLockFile(const std::string& path,
                                                         int extra_open_flags);
// Unlinks `path` if it still names `fd`'s inode, then closes `fd`. Close-only:
// it does not LOCK_UN, so a forked copy of the description is not unlocked.
void ReleaseRemovableOwnerLockFile(int fd, const std::string& path) noexcept;
#endif
DiskPageHeaderResult ReadDevicePageHeader(FileDevice* device,
                                          u32 page_size,
                                          u64 page_number,
                                          const DiskDevicePolicy& policy);
DiagnosticRecord MakeDiskDiagnostic(Status status,
                                    std::string diagnostic_code,
                                    std::string message_key,
                                    std::string path,
                                    std::string detail = {});

}  // namespace scratchbird::storage::disk
