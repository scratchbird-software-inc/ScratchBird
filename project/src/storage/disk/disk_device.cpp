// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "disk_device.hpp"
#include "route_ownership_lease.hpp"
#include "checked_condition.hpp"
#include "windows_data_ownership.hpp"

#include "metric_contracts.hpp"
#include "metric_producer.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace scratchbird::storage::disk {
namespace {

// Before FileDevice publishes ownership, all native handles are provisional.
// Error-string construction and other allocations may throw between native
// operations. The release lambdas clear their handle after explicit cleanup or
// transfer, making this guard safe on success and every exceptional exit.
template<class Release>
struct ProvisionalHandleCleanup {
  Release release;
  ~ProvisionalHandleCleanup() noexcept { release(); }
};
template<class Release>
ProvisionalHandleCleanup(Release) -> ProvisionalHandleCleanup<Release>;

using scratchbird::core::platform::DiagnosticArgument;
using scratchbird::core::platform::MakeDiagnostic;
using scratchbird::core::platform::Severity;
using scratchbird::core::platform::StatusCode;

Status DiskOkStatus() {
  return {StatusCode::ok, Severity::info, Subsystem::storage_disk};
}

Status DiskErrorStatus() {
  return {StatusCode::platform_required_feature_missing, Severity::error, Subsystem::storage_disk};
}

using Clock = std::chrono::steady_clock;

double ElapsedMicros(Clock::time_point start) {
  return static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
}

void RecordDiskError(const char* reason, const std::string& path) {
  (void)scratchbird::core::metrics::IncrementCounter(
      "sb_storage_device_errors_total",
      scratchbird::core::metrics::Labels({{"component", "storage.disk"}, {"reason", reason},
                                          {"device_class", path.empty() ? "unopened" : "file"}}),
      1.0,
      "storage_disk");
}

void RecordDiskHealth(const char* result, const DiskDevicePolicy& policy, const std::string& path) {
  (void)scratchbird::core::metrics::IncrementCounter(
      "sb_storage_device_health_checks_total",
      scratchbird::core::metrics::Labels({{"component", "storage.disk"}, {"result", result},
                                          {"access_mode", DiskAccessModeName(policy.access_mode)},
                                          {"device_class", path.empty() ? "unopened" : "file"}}),
      1.0,
      "storage_disk");
}

void RecordDiskPolicyViolation(const char* reason, const DiskDevicePolicy& policy, const std::string& path) {
  (void)scratchbird::core::metrics::IncrementCounter(
      "sb_storage_device_policy_violations_total",
      scratchbird::core::metrics::Labels({{"component", "storage.disk"}, {"reason", reason},
                                          {"unknown_page_policy", UnknownPagePolicyName(policy.unknown_page_policy)},
                                          {"device_class", path.empty() ? "unopened" : "file"}}),
      1.0,
      "storage_disk");
}

void RecordUnknownPageRejection(PageClassificationKind kind, const DiskDevicePolicy& policy) {
  (void)scratchbird::core::metrics::IncrementCounter(
      "sb_storage_unknown_page_rejections_total",
      scratchbird::core::metrics::Labels({{"component", "storage.disk"}, {"classification", PageClassificationKindName(kind)},
                                          {"unknown_page_policy", UnknownPagePolicyName(policy.unknown_page_policy)}}),
      1.0,
      "storage_disk");
}

IoResult DiskPolicyIoError(std::string diagnostic_code,
                           std::string message_key,
                           std::string path,
                           std::string detail = {}) {
  IoResult result;
  result.status = DiskErrorStatus();
  result.diagnostic = MakeDiskDiagnostic(result.status,
                                         std::move(diagnostic_code),
                                         std::move(message_key),
                                         std::move(path),
                                         std::move(detail));
  return result;
}

CheckedFileExtentResult DiskCheckedExtentError(std::string diagnostic_code,
                                               std::string message_key,
                                               std::string detail = {}) {
  CheckedFileExtentResult result;
  result.status = DiskErrorStatus();
  result.diagnostic = MakeDiskDiagnostic(result.status,
                                         std::move(diagnostic_code),
                                         std::move(message_key),
                                         {},
                                         std::move(detail));
  return result;
}

DiskHealthResult DiskHealthError(std::string diagnostic_code,
                                 std::string message_key,
                                 const FileDevice& device,
                                 const DiskDevicePolicy& policy,
                                 DiskHealthSnapshot snapshot,
                                 std::string detail = {}) {
  RecordDiskHealth("error", policy, device.path());
  DiskHealthResult result;
  result.status = DiskErrorStatus();
  result.snapshot = std::move(snapshot);
  result.snapshot.health = "error";
  result.diagnostic = MakeDiskDiagnostic(result.status,
                                         std::move(diagnostic_code),
                                         std::move(message_key),
                                         device.path(),
                                         std::move(detail));
  return result;
}

DiskPageHeaderResult DiskPageHeaderError(std::string diagnostic_code,
                                         std::string message_key,
                                         const FileDevice* device,
                                         const DiskDevicePolicy& policy,
                                         PageClassification classification,
                                         std::string detail = {}) {
  RecordUnknownPageRejection(classification.kind, policy);
  DiskPageHeaderResult result;
  result.status = DiskErrorStatus();
  result.classification = std::move(classification);
  result.diagnostic = MakeDiskDiagnostic(result.status,
                                         std::move(diagnostic_code),
                                         std::move(message_key),
                                         device == nullptr ? std::string{} : device->path(),
                                         std::move(detail));
  return result;
}

bool PolicyAllowsClassification(PageClassificationKind kind, const DiskDevicePolicy& policy) {
  switch (kind) {
    case PageClassificationKind::supported_local:
      return true;
    case PageClassificationKind::reserved_local:
    case PageClassificationKind::unknown_safe:
      return policy.unknown_page_policy == UnknownPagePolicy::allow_unknown_safe_read_only;
    case PageClassificationKind::cluster_only:
      return false;
    case PageClassificationKind::encrypted_or_opaque:
      return policy.unknown_page_policy == UnknownPagePolicy::allow_encrypted_opaque_read_only;
    case PageClassificationKind::invalid_magic:
    case PageClassificationKind::invalid_header:
    case PageClassificationKind::checksum_mismatch:
      return false;
  }
  return false;
}

bool AddWouldOverflow(u64 lhs, u64 rhs) {
  return lhs > std::numeric_limits<u64>::max() - rhs;
}

bool MulWouldOverflow(u64 lhs, u64 rhs) {
  return rhs != 0 && lhs > std::numeric_limits<u64>::max() / rhs;
}

enum class RouteOwnerProbeResult {
  kAvailable,
  kHeldByOtherProcess,
};

std::atomic<u64>& PathOpensWithoutRouteOwner() {
  static std::atomic<u64> count{0};
  return count;
}

std::atomic<u64>& PathOpensWithRouteOwner() {
  static std::atomic<u64> count{0};
  return count;
}

std::atomic<u64>& ServedDeviceOpens() {
  static std::atomic<u64> count{0};
  return count;
}

std::mutex& RouteOwnedStorageRegistryMutex() {
  static std::mutex mutex;
  return mutex;
}

std::map<std::string, std::shared_ptr<std::recursive_mutex>>&
RouteOwnedStorageRegistry() {
  static std::map<std::string, std::shared_ptr<std::recursive_mutex>> registry;
  return registry;
}

std::unique_lock<std::recursive_mutex> AcquireRouteOwnedStorageGuard(
    const std::string& path) {
  std::shared_ptr<std::recursive_mutex> mutex;
  {
    std::lock_guard<std::mutex> guard(RouteOwnedStorageRegistryMutex());
    auto& slot = RouteOwnedStorageRegistry()[path];
    if (!slot) {
      slot = std::make_shared<std::recursive_mutex>();
    }
    mutex = slot;
  }
  return std::unique_lock<std::recursive_mutex>(*mutex);
}

#ifdef _WIN32
std::string WindowsLastErrorText(DWORD error = ::GetLastError()) {
  char* buffer = nullptr;
  const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER |
                      FORMAT_MESSAGE_FROM_SYSTEM |
                      FORMAT_MESSAGE_IGNORE_INSERTS;
  const DWORD length = ::FormatMessageA(flags,
                                        nullptr,
                                        error,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        reinterpret_cast<LPSTR>(&buffer),
                                        0,
                                        nullptr);
  std::string message = length == 0 || buffer == nullptr
                            ? ("windows_error_" + std::to_string(error))
                            : std::string(buffer, length);
  if (buffer != nullptr) {
    ::LocalFree(buffer);
  }
  while (!message.empty() &&
         (message.back() == '\n' || message.back() == '\r' ||
          message.back() == ' ')) {
    message.pop_back();
  }
  return message;
}

bool WindowsSharingConflict(DWORD error) {
  return error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
}

bool DurableSyncHandle(HANDLE handle, std::string* detail, u32* native_error = nullptr) {
  if (::FlushFileBuffers(handle) != 0) {
    return true;
  }
  const auto error = ::GetLastError();
  if (native_error) *native_error = error;
  if (detail != nullptr) *detail = WindowsLastErrorText(error);
  return false;
}

DWORD ForcedOrderedWriteFileFlags(bool writable) {
  return writable ? FILE_FLAG_WRITE_THROUGH : 0;
}

// SEARCH_KEY: SB_CAREFUL_WRITE_PRECEDENCE -- the write-through flag a data
// handle opened (or duplicated from one opened) with this writability carries.
bool HandleHasForcedOrderedWrites(bool writable) noexcept {
  return (ForcedOrderedWriteFileFlags(writable) & FILE_FLAG_WRITE_THROUGH) != 0;
}

bool DurableSyncPath(const std::string& path, bool writable, std::string* detail) {
  const DWORD access = GENERIC_READ | (writable ? GENERIC_WRITE : 0);
  HANDLE handle = ::CreateFileA(path.c_str(),
                                access,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr,
                                OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL |
                                    ForcedOrderedWriteFileFlags(writable),
                                nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    if (detail != nullptr) {
      *detail = WindowsLastErrorText();
    }
    return false;
  }
  const bool ok = DurableSyncHandle(handle, detail);
  ::CloseHandle(handle);
  return ok;
}

bool DurableSyncParentDirectory(const std::string& path, std::string* detail) {
  std::filesystem::path parent = std::filesystem::path(path).parent_path();
  if (parent.empty()) {
    parent = ".";
  }
  HANDLE handle = ::CreateFileA(parent.string().c_str(),
                                GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr,
                                OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS,
                                nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    if (detail != nullptr) {
      *detail = WindowsLastErrorText();
    }
    return false;
  }
  const bool ok = DurableSyncHandle(handle, detail);
  ::CloseHandle(handle);
  return ok;
}

void* OpenOwnerLockFile(const std::string& path,
                        bool read_only,
                        bool* lock_held,
                        std::string* detail) {
  if (lock_held != nullptr) {
    *lock_held = false;
  }
  // Read-only data access does not permit a second database owner.
  const DWORD share_mode = 0;
  const DWORD access =
      read_only ? GENERIC_READ : (GENERIC_READ | GENERIC_WRITE);
  const DWORD flags = FILE_ATTRIBUTE_NORMAL |
                      ForcedOrderedWriteFileFlags(!read_only);
  HANDLE handle = ::CreateFileA(path.c_str(),
                                access,
                                share_mode,
                                nullptr,
                                OPEN_ALWAYS,
                                flags,
                                nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    if (lock_held != nullptr) {
      *lock_held = WindowsSharingConflict(error);
    }
    if (detail != nullptr) {
      *detail = WindowsLastErrorText(error);
    }
    return nullptr;
  }
  return handle;
}

bool WriteOwnerLockPayload(void* owner_lock_handle,
                           const std::string& payload,
                           std::string* detail) {
  HANDLE handle = static_cast<HANDLE>(owner_lock_handle);
  LARGE_INTEGER zero{};
  if (::SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN) == 0 ||
      ::SetEndOfFile(handle) == 0) {
    if (detail != nullptr) {
      *detail = WindowsLastErrorText();
    }
    return false;
  }
  DWORD written = 0;
  if (::WriteFile(handle,
                  payload.data(),
                  static_cast<DWORD>(payload.size()),
                  &written,
                  nullptr) == 0 ||
      written != payload.size()) {
    if (detail != nullptr) {
      *detail = WindowsLastErrorText();
    }
    return false;
  }
  return true;
}

void* OpenDataFileHandle(const std::string& path,
                         FileOpenMode mode,
                         bool read_only_open,
                         bool* created,
                         bool* exists,
                         std::string* detail) {
  if (created != nullptr) {
    *created = false;
  }
  if (exists != nullptr) {
    *exists = false;
  }
  DWORD disposition = OPEN_EXISTING;
  switch (mode) {
    case FileOpenMode::open_existing:
    case FileOpenMode::open_existing_read_only:
      disposition = OPEN_EXISTING;
      break;
    case FileOpenMode::create_new:
      disposition = CREATE_NEW;
      break;
    case FileOpenMode::create_or_truncate:
      // Actual truncation waits for native ownership and opened-file identity.
      disposition = OPEN_ALWAYS;
      break;
  }
  const DWORD access = GENERIC_READ | (read_only_open ? 0 : GENERIC_WRITE);
  const DWORD flags = FILE_ATTRIBUTE_NORMAL |
                      ForcedOrderedWriteFileFlags(!read_only_open);
  HANDLE handle = ::CreateFileA(path.c_str(),
                                access,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr,
                                disposition,
                                flags,
                                nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) {
      if (exists != nullptr) {
        *exists = true;
      }
    }
    if (detail != nullptr) {
      *detail = WindowsLastErrorText(error);
    }
    return nullptr;
  }
  const DWORD create_status = ::GetLastError();
  if (created != nullptr) {
    *created = mode == FileOpenMode::create_new ||
               (mode == FileOpenMode::create_or_truncate &&
                create_status != ERROR_ALREADY_EXISTS);
  }
  return handle;
}

bool CloseDataFileHandle(void* file_handle, std::string* detail) {
  if (file_handle == nullptr) {
    return true;
  }
  if (::CloseHandle(static_cast<HANDLE>(file_handle)) != 0) {
    return true;
  }
  if (detail != nullptr) {
    *detail = WindowsLastErrorText();
  }
  return false;
}

OVERLAPPED OffsetToOverlapped(u64 offset) {
  OVERLAPPED overlapped{};
  overlapped.Offset = static_cast<DWORD>(offset & 0xffffffffu);
  overlapped.OffsetHigh = static_cast<DWORD>((offset >> 32) & 0xffffffffu);
  return overlapped;
}

bool NativeReadAt(void* file_handle,
                  u64 offset,
                  void* buffer,
                  usize bytes,
                  usize* transferred,
                  std::string* detail, u32* native_error = nullptr) {
  HANDLE handle = static_cast<HANDLE>(file_handle);
  auto* cursor = static_cast<char*>(buffer);
  usize total = 0;
  while (total < bytes) {
    const DWORD chunk = static_cast<DWORD>(std::min<usize>(
        bytes - total,
        static_cast<usize>(std::numeric_limits<DWORD>::max())));
    OVERLAPPED overlapped = OffsetToOverlapped(offset + total);
    DWORD read = 0;
    if (::ReadFile(handle, cursor + total, chunk, &read, &overlapped) == 0) {
      const DWORD error = ::GetLastError();
      if (error == ERROR_HANDLE_EOF) {
        break;
      }
      if (native_error) *native_error = error;
      if (detail != nullptr) {
        *detail = WindowsLastErrorText(error);
      }
      if (transferred != nullptr) {
        *transferred = total;
      }
      return false;
    }
    if (read == 0) {
      break;
    }
    total += static_cast<usize>(read);
  }
  if (transferred != nullptr) {
    *transferred = total;
  }
  return total == bytes;
}

bool NativeWriteAt(void* file_handle,
                   u64 offset,
                   const void* buffer,
                   usize bytes,
                   usize* transferred,
                   std::string* detail, u32* native_error = nullptr) {
  HANDLE handle = static_cast<HANDLE>(file_handle);
  const auto* cursor = static_cast<const char*>(buffer);
  usize total = 0;
  while (total < bytes) {
    const DWORD chunk = static_cast<DWORD>(std::min<usize>(
        bytes - total,
        static_cast<usize>(std::numeric_limits<DWORD>::max())));
    OVERLAPPED overlapped = OffsetToOverlapped(offset + total);
    DWORD written = 0;
    const bool success = ::WriteFile(handle, cursor + total, chunk, &written, &overlapped) != 0;
    if (!success || written == 0) {
      const auto error = success ? DWORD{0} : ::GetLastError();
      if (native_error) *native_error = error;
      if (detail != nullptr) {
        *detail = success ? "short write" : WindowsLastErrorText(error);
      }
      if (transferred != nullptr) {
        *transferred = total;
      }
      return false;
    }
    total += static_cast<usize>(written);
  }
  if (transferred != nullptr) {
    *transferred = total;
  }
  return true;
}

bool NativeFileSize(void* file_handle, u64* size_bytes, std::string* detail,
                    u32* native_error = nullptr) {
  LARGE_INTEGER size{};
  if (::GetFileSizeEx(static_cast<HANDLE>(file_handle), &size) == 0) {
    const auto error = ::GetLastError();
    if (native_error) *native_error = error;
    if (detail != nullptr) {
      *detail = WindowsLastErrorText(error);
    }
    return false;
  }
  if (size.QuadPart < 0) {
    if (detail != nullptr) {
      *detail = "negative file size";
    }
    return false;
  }
  if (size_bytes != nullptr) {
    *size_bytes = static_cast<u64>(size.QuadPart);
  }
  return true;
}

bool NativePreallocateExtent(void* file_handle,
                             u64 offset,
                             u64 bytes,
                             std::string* strategy,
                             bool* unsupported,
                             std::string* detail) {
  if (unsupported != nullptr) {
    *unsupported = false;
  }
  if (AddWouldOverflow(offset, bytes)) {
    if (detail != nullptr) {
      *detail = "requested extent exceeds Windows allocation range";
    }
    return false;
  }
  const u64 end = offset + bytes;
  if (end > static_cast<u64>(std::numeric_limits<LONGLONG>::max())) {
    if (detail != nullptr) {
      *detail = "requested extent exceeds Windows allocation range";
    }
    return false;
  }
  FILE_ALLOCATION_INFO allocation_info{};
  allocation_info.AllocationSize.QuadPart = static_cast<LONGLONG>(end);
  if (::SetFileInformationByHandle(static_cast<HANDLE>(file_handle),
                                   FileAllocationInfo,
                                   &allocation_info,
                                   sizeof(allocation_info)) != 0) {
    if (strategy != nullptr) {
      *strategy = "windows_file_allocation_info";
    }
    return true;
  }
  const DWORD error = ::GetLastError();
  if (unsupported != nullptr) {
    *unsupported = error == ERROR_INVALID_PARAMETER ||
                   error == ERROR_INVALID_FUNCTION ||
                   error == ERROR_NOT_SUPPORTED;
  }
  if (detail != nullptr) {
    *detail = WindowsLastErrorText(error);
  }
  return false;
}

RouteOwnerProbeResult ProbeRouteOwnerLock(const std::string& path,
                                          std::string* detail) {
  const std::string route_lock_path = path + ".sb.route.owner.lock";
  if (!std::filesystem::exists(route_lock_path)) {
    return RouteOwnerProbeResult::kAvailable;
  }
  HANDLE handle = ::CreateFileA(route_lock_path.c_str(),
                                GENERIC_READ | GENERIC_WRITE,
                                0,
                                nullptr,
                                OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL,
                                nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    if (detail != nullptr) {
      *detail = route_lock_path + ":" + WindowsLastErrorText();
    }
    return RouteOwnerProbeResult::kHeldByOtherProcess;
  }
  ::CloseHandle(handle);
  return RouteOwnerProbeResult::kAvailable;
}
#else
int FileOpenCloexecFlag() {
#ifdef O_CLOEXEC
  return O_CLOEXEC;
#else
  return 0;
#endif
}

int ForcedOrderedWriteOpenFlag() {
#ifdef O_DSYNC
  return O_DSYNC;
#elif defined(O_SYNC)
  return O_SYNC;
#else
  return 0;
#endif
}

// SEARCH_KEY: SB_CAREFUL_WRITE_PRECEDENCE -- read the flag back from the
// descriptor actually held. A served or source-transferred device duplicates
// the owner's descriptor and inherits its status flags, not requested ones.
bool DescriptorHasForcedOrderedWrites(int fd) noexcept {
  if (fd < 0) return false;
  const int flags = ::fcntl(fd, F_GETFL);
  if (flags < 0 || (flags & O_ACCMODE) == O_RDONLY) return false;
  bool forced = false;
#ifdef O_DSYNC
  forced = forced || (flags & O_DSYNC) == O_DSYNC;
#endif
#ifdef O_SYNC
  forced = forced || (flags & O_SYNC) == O_SYNC;
#endif
  return forced;
}

bool DurableSyncFd(int fd, std::string* detail, u32* native_error = nullptr) {
  if (::fsync(fd) == 0) {
    return true;
  }
  const int error = errno;
  if (native_error) *native_error = static_cast<u32>(error);
  if (detail != nullptr) *detail = std::strerror(error);
  return false;
}

bool DurableSyncPath(const std::string& path, bool writable, std::string* detail) {
  const int flags = (writable ? O_RDWR : O_RDONLY) |
                    (writable ? ForcedOrderedWriteOpenFlag() : 0) |
                    FileOpenCloexecFlag();
  const int fd = ::open(path.c_str(), flags);
  if (fd < 0) {
    if (detail != nullptr) {
      *detail = std::strerror(errno);
    }
    return false;
  }
  const bool ok = DurableSyncFd(fd, detail);
  (void)::close(fd);
  return ok;
}

bool DurableSyncParentDirectory(const std::string& path, std::string* detail) {
  std::filesystem::path parent = std::filesystem::path(path).parent_path();
  if (parent.empty()) {
    parent = ".";
  }
  const int flags = O_RDONLY | O_DIRECTORY | FileOpenCloexecFlag();
  const int fd = ::open(parent.string().c_str(), flags);
  if (fd < 0) {
    if (detail != nullptr) {
      *detail = std::strerror(errno);
    }
    return false;
  }
  const bool ok = DurableSyncFd(fd, detail);
  (void)::close(fd);
  return ok;
}

int LockDataFile(int fd) {
  struct stat info{};
  if (::fstat(fd, &info) != 0) return errno;
  if (!S_ISREG(info.st_mode)) return EINVAL;
  if (::flock(fd, LOCK_EX | LOCK_NB) != 0) return errno;
  return 0;
}

int OpenDataFileHandle(const std::string& path,
                       FileOpenMode mode,
                       bool read_only_open,
                       bool* created,
                       bool* exists,
                       std::string* detail) {
  if (created != nullptr) {
    *created = false;
  }
  if (exists != nullptr) {
    *exists = false;
  }
  int flags = read_only_open ? O_RDONLY : O_RDWR;
  if (mode == FileOpenMode::create_new) {
    flags |= O_CREAT | O_EXCL;
  } else if (mode == FileOpenMode::create_or_truncate) {
    if (!std::filesystem::exists(path) && created != nullptr) {
      *created = true;
    }
    // Truncation must wait until the actual inode has been exclusively owned.
    flags |= O_CREAT;
  }
  if (!read_only_open) {
    flags |= ForcedOrderedWriteOpenFlag();
  }
  flags |= FileOpenCloexecFlag();
  const int fd = ::open(path.c_str(), flags, 0600);
  if (fd < 0) {
    const int saved_errno = errno;
    if (saved_errno == EEXIST && exists != nullptr) {
      *exists = true;
    }
    if (detail != nullptr) {
      *detail = std::strerror(saved_errno);
    }
    return -1;
  }
  if (mode == FileOpenMode::create_new && created != nullptr) {
    *created = true;
  }
  return fd;
}

bool CloseDataFileHandle(int fd, std::string* detail) {
  if (fd < 0) {
    return true;
  }
  if (::close(fd) != 0) {
    if (detail != nullptr) {
      *detail = std::strerror(errno);
    }
    return false;
  }
  return true;
}

bool NativeReadAt(int fd,
                  u64 offset,
                  void* buffer,
                  usize bytes,
                  usize* transferred,
                  std::string* detail, u32* native_error = nullptr) {
  auto* cursor = static_cast<char*>(buffer);
  usize total = 0;
  while (total < bytes) {
    const auto chunk = static_cast<std::size_t>(
        std::min<usize>(bytes - total,
                        static_cast<usize>(std::numeric_limits<ssize_t>::max())));
    const auto rc = ::pread(fd,
                            cursor + total,
                            chunk,
                            static_cast<off_t>(offset + total));
    if (rc < 0) {
      const int error = errno;
      if (error == EINTR) {
        continue;
      }
      if (native_error) *native_error = static_cast<u32>(error);
      if (detail != nullptr) {
        *detail = std::strerror(error);
      }
      if (transferred != nullptr) {
        *transferred = total;
      }
      return false;
    }
    if (rc == 0) {
      break;
    }
    total += static_cast<usize>(rc);
  }
  if (transferred != nullptr) {
    *transferred = total;
  }
  return total == bytes;
}

bool NativeWriteAt(int fd,
                   u64 offset,
                   const void* buffer,
                   usize bytes,
                   usize* transferred,
                   std::string* detail, u32* native_error = nullptr) {
  const auto* cursor = static_cast<const char*>(buffer);
  usize total = 0;
  while (total < bytes) {
    const auto chunk = static_cast<std::size_t>(
        std::min<usize>(bytes - total,
                        static_cast<usize>(std::numeric_limits<ssize_t>::max())));
    const auto rc = ::pwrite(fd,
                             cursor + total,
                             chunk,
                             static_cast<off_t>(offset + total));
    if (rc < 0) {
      const int error = errno;
      if (error == EINTR) {
        continue;
      }
      if (native_error) *native_error = static_cast<u32>(error);
      if (detail != nullptr) {
        *detail = std::strerror(error);
      }
      if (transferred != nullptr) {
        *transferred = total;
      }
      return false;
    }
    if (rc == 0) {
      if (detail != nullptr) {
        *detail = "short write";
      }
      if (transferred != nullptr) {
        *transferred = total;
      }
      return false;
    }
    total += static_cast<usize>(rc);
  }
  if (transferred != nullptr) {
    *transferred = total;
  }
  return true;
}

bool NativeFileSize(int fd, u64* size_bytes, std::string* detail,
                    u32* native_error = nullptr) {
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    const int error = errno;
    if (native_error) *native_error = static_cast<u32>(error);
    if (detail != nullptr) {
      *detail = std::strerror(error);
    }
    return false;
  }
  if (st.st_size < 0) {
    if (detail != nullptr) {
      *detail = "negative file size";
    }
    return false;
  }
  if (size_bytes != nullptr) {
    *size_bytes = static_cast<u64>(st.st_size);
  }
  return true;
}

bool NativePreallocateExtent(int fd,
                             u64 offset,
                             u64 bytes,
                             std::string* strategy,
                             bool* unsupported,
                             std::string* detail,
                             int* native_error) {  // NEW (growth S1): the errno posix_fallocate returned (0 on success)
  if (native_error != nullptr) {
    *native_error = 0;
  }
  if (unsupported != nullptr) {
    *unsupported = false;
  }
  if (bytes == 0) {
    if (strategy != nullptr) {
      *strategy = "posix_fallocate";
    }
    return true;
  }
  if (offset > static_cast<u64>(std::numeric_limits<off_t>::max()) ||
      bytes > static_cast<u64>(std::numeric_limits<off_t>::max())) {
    if (detail != nullptr) {
      *detail = "requested extent exceeds off_t range";
    }
    return false;
  }
#if defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
  const int rc = ::posix_fallocate(fd,
                                   static_cast<off_t>(offset),
                                   static_cast<off_t>(bytes));
  if (rc == 0) {
    if (strategy != nullptr) {
      *strategy = "posix_fallocate";
    }
    return true;
  }
  if (unsupported != nullptr) {
    *unsupported = rc == EOPNOTSUPP || rc == ENOSYS;
  }
  if (native_error != nullptr) {
    *native_error = rc;
  }
  if (detail != nullptr) {
    *detail = std::strerror(rc);
  }
  return false;
#else
  if (unsupported != nullptr) {
    *unsupported = true;
  }
  if (detail != nullptr) {
    *detail = "platform extent preallocation API unavailable";
  }
  return false;
#endif
}

// CAUTION: kHeldByOtherProcess is not evidence of another process. flock state
// belongs to an open file description, not to a process, so flock on the
// descriptor opened here fails just the same when THIS process already holds
// the lock on a different descriptor. The result means "held by some other open
// file description", and the only authority on whether the holder is us is the
// process-local lease registry consulted before this probe. A refusal built on
// this probe already misled an investigation into concluding two processes
// owned one route; do not read it as a process attribution.
RouteOwnerProbeResult ProbeRouteOwnerLock(const std::string& path,
                                          std::string* detail) {
  const std::string route_lock_path = path + ".sb.route.owner.lock";
  if (!std::filesystem::exists(route_lock_path)) {
    return RouteOwnerProbeResult::kAvailable;
  }
  const int fd = ::open(route_lock_path.c_str(), O_RDWR | FileOpenCloexecFlag());
  if (fd < 0) {
    // The owner removed it on close after the existence check above
    // (SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE): nobody holds it.
    if (errno == ENOENT) return RouteOwnerProbeResult::kAvailable;
    if (detail != nullptr) {
      *detail = route_lock_path + ":" + std::strerror(errno);
    }
    return RouteOwnerProbeResult::kHeldByOtherProcess;
  }
  if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
    const int saved_errno = errno;
    (void)::close(fd);
    if (detail != nullptr) {
      *detail = route_lock_path + ":" + std::strerror(saved_errno);
    }
    return RouteOwnerProbeResult::kHeldByOtherProcess;
  }
  (void)::flock(fd, LOCK_UN);
  (void)::close(fd);
  return RouteOwnerProbeResult::kAvailable;
}
#endif

}  // namespace

namespace {
std::uint64_t OwnershipProcessId() {
#ifdef _WIN32
  return static_cast<std::uint64_t>(::GetCurrentProcessId());
#else
  return static_cast<std::uint64_t>(::getpid());
#endif
}

struct RouteLeaseRegistry {
  const std::uint64_t process_id = OwnershipProcessId();
  std::mutex mutex;
  std::map<std::string, std::weak_ptr<RouteOwnershipLease>> leases;
};

RouteLeaseRegistry& LeaseRegistry() {
  static RouteLeaseRegistry registry;
  return registry;
}
}  // namespace

struct RouteOwnershipLease::DrainSignal {
  core::platform::CheckedCondition changed;
};

RouteOwnershipLease::RouteOwnershipLease(std::string route_path,
                                         std::uint64_t owner_pid,RouteStorageAccess access,
                                         DatabaseFileOwnership ownership)
    : route_path_(std::move(route_path)), owner_pid_(owner_pid),storage_access_(access),
      ownership_(ownership) {}

// A distinct control block counts one admitted borrow, not arbitrary references
// to the route owner. Allocate before incrementing; copies retain the same pin.
// A FileDevice keeps this admission even while blocked on its legacy path guard.
struct RouteOwnershipLease::BorrowPin {
  explicit BorrowPin(std::shared_ptr<RouteOwnershipLease> owner) : owner(std::move(owner)) {}
  ~BorrowPin() {
    auto& registry = LeaseRegistry();
    if (!counted || owner->owner_pid_ != OwnershipProcessId() ||
        registry.process_id != OwnershipProcessId()) return;
    std::lock_guard<std::mutex> guard(registry.mutex);
    --owner->legacy_borrowers_;
    if (owner->drain_signal_ && !owner->drain_signal_->changed.NotifyAll()) std::terminate();
  }
  std::shared_ptr<RouteOwnershipLease> owner;
  bool counted = false;
};

std::shared_ptr<RouteOwnershipLease> RouteOwnershipLease::PinBorrowLocked(
    const std::shared_ptr<RouteOwnershipLease>& owner) {
  if (owner->legacy_borrowers_ == std::numeric_limits<std::uint64_t>::max()) return {};
  auto pin = std::make_shared<BorrowPin>(owner);
  ++owner->legacy_borrowers_;
  pin->counted = true;
  return std::shared_ptr<RouteOwnershipLease>(std::move(pin), owner.get());
}


std::optional<std::uint64_t> RouteOwnershipLease::ObserveLegacyBorrowers() const noexcept {
  try {
    auto& registry = LeaseRegistry();
    if (owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) return {};
    std::lock_guard<std::mutex> guard(registry.mutex);
    return legacy_borrowers_;
  } catch (...) { return {}; }
}


RouteSourceTransitionResult RouteOwnershipLease::BeginNativeSourceTransition(
    const std::shared_ptr<RouteOwnershipLease>& owner) noexcept {
  RouteSourceTransitionResult out;
  try {
    // The supplied reference can be a mutable DatabaseOwnershipLock member.
    // Pin it before an allocator callback can withdraw/reset that member.
    auto retained = owner;
    if (!retained) return out;
    auto& registry = LeaseRegistry();
    if (retained->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) {
      out.error = RouteSourceTransitionError::wrong_process; return out;
    }
    {
      std::lock_guard<std::mutex> guard(registry.mutex);
      if (!retained->valid() || !retained->issuing_) {
        out.error = RouteSourceTransitionError::withdrawn; return out;
      }
      out.transition = retained->transition_.lock();
      if (out.transition) {
        retained->accepting_ = false;
        retained->transition_started_ = true;
        out.error = RouteSourceTransitionError::none;
        return out;
      }
    }
    // Neither allocation nor destruction of a losing candidate/expired weak
    // observer may run under the registry mutex. Reentrant admission can win
    // here, or withdrawal can invalidate this provisional attempt.
    auto candidate = std::shared_ptr<RouteSourceTransition>(new RouteSourceTransition(retained));
    std::weak_ptr<RouteSourceTransition> previous;
    if (retained->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) {
      out.error = RouteSourceTransitionError::wrong_process; return out;
    }
    {
      std::lock_guard<std::mutex> guard(registry.mutex);
      if (!retained->valid() || !retained->issuing_) {
        out.error = RouteSourceTransitionError::withdrawn; return out;
      }
      out.transition = retained->transition_.lock();
      if (!out.transition) {
        previous.swap(retained->transition_);
        retained->transition_ = candidate;
        out.transition = std::move(candidate);
      }
      // Publish the actual fence only after final owning-state validation.
      // Recreating a dropped observer never reopens legacy admission.
      retained->accepting_ = false;
      retained->transition_started_ = true;
      out.error = RouteSourceTransitionError::none;
    }
  } catch (const std::bad_alloc&) { out.error = RouteSourceTransitionError::resource_exhausted; }
    catch (...) { out.error = RouteSourceTransitionError::lock_failure; }
  return out;
}

RouteSourceDrainObservation RouteSourceTransition::ObserveDrain() const noexcept {
  RouteSourceDrainObservation out;
  try {
    auto& registry = LeaseRegistry();
    if (owner_->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) {
      out.state = RouteSourceDrainState::wrong_process; return out;
    }
    std::lock_guard<std::mutex> guard(registry.mutex);
    out.legacy_borrowers = owner_->legacy_borrowers_;
    if (!owner_->issuing_ || !owner_->valid()) out.state = RouteSourceDrainState::withdrawn;
    else out.state = out.legacy_borrowers ? RouteSourceDrainState::pending : RouteSourceDrainState::drained;
  } catch (...) { out.state = RouteSourceDrainState::lock_failure; }
  return out;
}

RouteSourceDrainWaitResult RouteSourceTransition::BeginDrainWait(
    std::chrono::steady_clock::time_point deadline) const noexcept {
  RouteSourceDrainWaitResult out;
  try {
    auto& registry = LeaseRegistry();
    if (owner_->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) {
      out.error = RouteSourceTransitionError::wrong_process; return out;
    }
    if (deadline == std::chrono::steady_clock::time_point::max()) {
      out.error = RouteSourceTransitionError::invalid_deadline; return out;
    }
    std::lock_guard<std::mutex> guard(registry.mutex);
    if (!owner_->issuing_ || !owner_->valid()) {
      out.error = RouteSourceTransitionError::withdrawn; return out;
    }
    if (!owner_->drain_signal_)
      owner_->drain_signal_ = std::make_unique<RouteOwnershipLease::DrainSignal>();
    out.wait = std::shared_ptr<RouteSourceDrainWait>(new RouteSourceDrainWait(owner_, deadline));
    out.error = RouteSourceTransitionError::none;
  } catch (const std::bad_alloc&) { out.error = RouteSourceTransitionError::resource_exhausted; }
    catch (...) { out.error = RouteSourceTransitionError::lock_failure; }
  return out;
}

RouteSourceDrainWaitObservation RouteSourceDrainWait::Observe() const noexcept {
  RouteSourceDrainWaitObservation out;
  try {
    auto& registry = LeaseRegistry();
    if (owner_->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) {
      out.state = RouteSourceDrainWaitState::wrong_process; return out;
    }
    std::lock_guard<std::mutex> guard(registry.mutex);
    out.state = state_;
    out.legacy_borrowers = state_ == RouteSourceDrainWaitState::pending ?
        owner_->legacy_borrowers_ : completed_borrowers_;
    out.parked_waiters = parked_waiters_;
  } catch (...) { out.state = RouteSourceDrainWaitState::lock_failure; }
  return out;
}

RouteSourceDrainCancelResult RouteSourceDrainWait::Cancel() noexcept {
  try {
    auto& registry = LeaseRegistry();
    if (owner_->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId())
      return RouteSourceDrainCancelResult::wrong_process;
    std::lock_guard<std::mutex> guard(registry.mutex);
    if (state_ != RouteSourceDrainWaitState::pending)
      return RouteSourceDrainCancelResult::already_completed;
    state_ = RouteSourceDrainWaitState::cancelled;
    completed_borrowers_ = owner_->legacy_borrowers_;
    if (!owner_->drain_signal_->changed.NotifyAll()) {
      state_ = RouteSourceDrainWaitState::lock_failure;
      return RouteSourceDrainCancelResult::lock_failure;
    }
    return RouteSourceDrainCancelResult::requested;
  } catch (...) { return RouteSourceDrainCancelResult::lock_failure; }
}

RouteSourceDrainWaitObservation RouteSourceDrainWait::Wait() noexcept {
  using S = RouteSourceDrainWaitState;
  RouteSourceDrainWaitObservation out;
  try {
    auto& registry = LeaseRegistry();
    if (owner_->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) {
      out.state = S::wrong_process; return out;
    }
    std::unique_lock<std::mutex> guard(registry.mutex);
    const auto finish = [&](S state) {
      state_ = state;
      completed_borrowers_ = owner_->legacy_borrowers_;
      if (!owner_->drain_signal_->changed.NotifyAll()) std::terminate();
    };
    while (state_ == S::pending) {
      if (!owner_->issuing_ || !owner_->valid()) { finish(S::withdrawn); break; }
      if (!owner_->legacy_borrowers_) { finish(S::drained); break; }
      if (std::chrono::steady_clock::now() >= deadline_) { finish(S::deadline_expired); break; }
      if (parked_waiters_ == std::numeric_limits<std::uint64_t>::max()) {
        out.state = S::resource_exhausted; out.legacy_borrowers = owner_->legacy_borrowers_;
        out.parked_waiters = parked_waiters_; return out;
      }
      ++parked_waiters_;
      bool woke = false;
      try { woke = owner_->drain_signal_->changed.Wait(guard, deadline_); }
      catch (...) {
        // A failing native wait must still return with its predicate owned.
        if (!guard.owns_lock()) std::terminate();
      }
      --parked_waiters_;
      if (!woke && state_ == S::pending) finish(S::lock_failure);
    }
    out.state = state_; out.legacy_borrowers = completed_borrowers_;
    out.parked_waiters = parked_waiters_;
  } catch (...) { out.state = S::lock_failure; }
  return out;
}

#ifndef _WIN32
namespace {
void UnlinkOwnerLockPathIfHeld(int fd, const std::string& path) noexcept;
}  // namespace
#endif

RouteOwnershipLease::~RouteOwnershipLease() {
  // fork inherits the condition's waiter bits, not the threads which clear
  // them. Do not destroy or inspect that inherited synchronization object.
  // The child must exec before new registry use; its copied allocation is
  // abandoned until process replacement/exit, never in the owning process.
  if (owner_pid_ != OwnershipProcessId()) (void)drain_signal_.release();
#ifdef _WIN32
  if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE)
    ::CloseHandle(static_cast<HANDLE>(handle_));
  if (storage_handle_ != nullptr && storage_handle_ != INVALID_HANDLE_VALUE)
    ::CloseHandle(static_cast<HANDLE>(storage_handle_));
  if (data_handle_ != nullptr && data_handle_ != INVALID_HANDLE_VALUE)
    ::CloseHandle(static_cast<HANDLE>(data_handle_));
  if(write_data_handle_&&write_data_handle_!=INVALID_HANDLE_VALUE)
    ::CloseHandle(static_cast<HANDLE>(write_data_handle_));
#else
  // Close, never LOCK_UN: a fork may share these open-file descriptions.
  // The last process-local reader pin retains both native handles.
  // SEARCH_KEY: SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE -- this is the final
  // release of server ownership, so the owning process removes both lock
  // files while still holding them. An inherited copy removes nothing.
  // A native lease created no lock file and removes none.
  if (owner_pid_ == OwnershipProcessId() && !native_data_file()) {
    static constexpr std::string_view kRouteSuffix = ".sb.route.owner.lock";
    if (route_path_.size() > kRouteSuffix.size() &&
        std::string_view(route_path_).substr(route_path_.size() - kRouteSuffix.size()) ==
            kRouteSuffix) {
      UnlinkOwnerLockPathIfHeld(storage_handle_,
          route_path_.substr(0, route_path_.size() - kRouteSuffix.size()) + ".sb.owner.lock");
      UnlinkOwnerLockPathIfHeld(handle_, route_path_);
    }
  }
  if (handle_ >= 0) (void)::close(handle_);
  if (storage_handle_ >= 0) (void)::close(storage_handle_);
  if (data_fd_ >= 0) (void)::close(data_fd_);
  if(write_data_fd_>=0)(void)::close(write_data_fd_);
#endif
}

RouteWriteCustodyState RouteOwnershipLease::ObserveWriteCustody() const noexcept {
  auto& registry=LeaseRegistry();
  if(owner_pid_!=OwnershipProcessId()||registry.process_id!=OwnershipProcessId())
    return RouteWriteCustodyState::wrong_process;
  try {
    std::lock_guard<std::mutex> guard(registry.mutex);
    if(!issuing_||!valid())return RouteWriteCustodyState::withdrawn;
    if(storage_access_!=RouteStorageAccess::read_write)return RouteWriteCustodyState::not_requested;
#ifdef _WIN32
    return write_data_handle_?RouteWriteCustodyState::retained:RouteWriteCustodyState::primary_not_bound;
#else
    return write_data_fd_>=0?RouteWriteCustodyState::retained:RouteWriteCustodyState::primary_not_bound;
#endif
  }catch(...){return RouteWriteCustodyState::lock_failure;}
}

RouteSourceTransitionError RouteSourceTransition::BeginSourceAdmission(
    std::unique_ptr<FileDevice>& primary,RouteSourceAdmissionKind kind) noexcept {
  using E = RouteSourceTransitionError;
  try {
    auto& registry = LeaseRegistry();
    if (owner_->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId())
      return E::wrong_process;
    if (std::this_thread::get_id() != opening_thread_) return E::wrong_thread;
    if (primary) return E::invalid_owner;
    std::lock_guard<std::mutex> guard(registry.mutex);
    if (!owner_->issuing_ || !owner_->valid()) return E::withdrawn;
    if (owner_->source_transferred_) return E::already_transferred;
    if (owner_->source_admission_active_) return E::admission_busy;
    if (owner_->legacy_borrowers_) return E::not_drained;
    const bool writing=kind==RouteSourceAdmissionKind::initial_writer;
    if(kind!=RouteSourceAdmissionKind::read_only&&!writing)return E::invalid_owner;
    if(writing&&owner_->storage_access_!=RouteStorageAccess::read_write)return E::writable_not_requested;
    auto device = std::make_unique<FileDevice>();
    // Diagnostic path only. The actual retained object is the source, even
    // after unlink/rename/replacement. No path mutex or new path open is used.
    device->path_ = owner_->route_path_;
    device->metric_device_class_ = "file";
#ifdef _WIN32
    const auto original=writing?owner_->write_data_handle_:owner_->data_handle_;
    if (!original) return E::primary_not_bound;
    HANDLE duplicate = nullptr;
    if (!::DuplicateHandle(::GetCurrentProcess(), static_cast<HANDLE>(original),
          ::GetCurrentProcess(), &duplicate, writing?(GENERIC_READ|GENERIC_WRITE):GENERIC_READ, FALSE, 0)) return E::io_failure;
    device->file_handle_ = duplicate;
#else
    const int original=writing?owner_->write_data_fd_:owner_->data_fd_;
    if (original < 0) return E::primary_not_bound;
    if(writing){
      struct stat read_inode{},write_inode{};
      if(::fstat(owner_->data_fd_,&read_inode)!=0||::fstat(original,&write_inode)!=0)return E::io_failure;
      if(!S_ISREG(write_inode.st_mode)||read_inode.st_dev!=write_inode.st_dev||read_inode.st_ino!=write_inode.st_ino)
        return E::invalid_owner;
      const int flags=::fcntl(original,F_GETFL);
      if(flags<0)return E::io_failure;
      if((flags&O_ACCMODE)!=O_RDWR)return E::writable_not_requested;
    }
#ifdef F_DUPFD_CLOEXEC
    const int duplicate = ::fcntl(original, F_DUPFD_CLOEXEC, 0);
#else
    const int duplicate = ::dup(original);
#endif
    if (duplicate < 0) return E::io_failure;
    device->file_fd_ = duplicate;
#ifndef F_DUPFD_CLOEXEC
    if (::fcntl(duplicate, F_SETFD, FD_CLOEXEC) != 0) return E::io_failure;
#endif
#endif
    // An uncounted private pin is legitimate only after all legacy admissions
    // drained, and remains inaccessible until native validation commits.
    device->route_owner_lease_ = owner_;
    device->open_process_id_ = OwnershipProcessId();
    device->open_thread_id_ = std::this_thread::get_id();
    device->read_only_ = !writing;
#ifdef _WIN32
    device->forced_ordered_writes_.store(HandleHasForcedOrderedWrites(writing), std::memory_order_release);
#else
    device->forced_ordered_writes_.store(writing && DescriptorHasForcedOrderedWrites(duplicate),
                                         std::memory_order_release);
#endif
    device->capabilities_.write_at = writing;
    device->capabilities_.extent_preallocation = writing;
    owner_->source_admission_kind_=kind;
    owner_->source_admission_active_ = true;
    primary = std::move(device);
    return E::none;
  } catch (const std::bad_alloc&) { return E::resource_exhausted; }
    catch (...) { return E::lock_failure; }
}

RouteSourceTransitionError RouteSourceTransition::CommitSourceAdmission() noexcept {
  using E = RouteSourceTransitionError;
  try {
    auto& registry = LeaseRegistry();
    if (owner_->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId())
      return E::wrong_process;
    std::lock_guard<std::mutex> guard(registry.mutex);
    if (!owner_->issuing_ || !owner_->valid()) return E::withdrawn;
    if (owner_->source_transferred_) return E::already_transferred;
    if (!owner_->source_admission_active_) return E::invalid_owner;
    if (owner_->legacy_borrowers_) return E::not_drained;
    owner_->source_transferred_ = true;
    owner_->source_transferred_as_writer_=owner_->source_admission_kind_==RouteSourceAdmissionKind::initial_writer;
    owner_->source_admission_active_ = false;
    return E::none;
  } catch (...) { return E::lock_failure; }
}

void RouteSourceTransition::AbortSourceAdmission() noexcept {
  auto& registry = LeaseRegistry();
  if (owner_->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) return;
  std::lock_guard<std::mutex> guard(registry.mutex);
  owner_->source_admission_active_ = false;
  owner_->source_admission_kind_=RouteSourceAdmissionKind::read_only;
}

RouteSourceTransitionError RouteSourceTransition::CheckTransferredWriterAdmission() const noexcept {
  using E=RouteSourceTransitionError;
  auto& registry=LeaseRegistry();
  if(owner_->owner_pid_!=OwnershipProcessId()||registry.process_id!=OwnershipProcessId())return E::wrong_process;
  try{
    std::lock_guard<std::mutex> guard(registry.mutex);
    if(!owner_->issuing_||!owner_->valid())return E::withdrawn;
    if(!owner_->source_transferred_||!owner_->source_transferred_as_writer_)return E::invalid_owner;
    return E::none;
  }catch(...){return E::lock_failure;}
}

bool RouteOwnershipLease::valid() const {
  if (owner_pid_ != OwnershipProcessId()) return false;
  // SB_NATIVE_DATA_FILE_OWNERSHIP: a native owner holds no lock-file handles;
  // it is valid exactly while it retains the flocked data-file descriptor.
#ifdef _WIN32
  if (native_data_file()) return data_handle_ != nullptr && data_handle_ != INVALID_HANDLE_VALUE;
#else
  if (native_data_file()) return data_fd_ >= 0;
#endif
#ifdef _WIN32
  return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE &&
         storage_handle_ != nullptr && storage_handle_ != INVALID_HANDLE_VALUE;
#else
  return handle_ >= 0 && storage_handle_ >= 0;
#endif
}

bool RouteOwnershipLease::may_bind() const {
  if (native_data_file()) return owner_pid_ == OwnershipProcessId();
  return valid();
}

bool RouteOwnershipLease::Publish(const std::shared_ptr<RouteOwnershipLease>& self) {
  auto& registry = LeaseRegistry();
  // A child must exec before using an inherited registry, including its mutex.
  if (!valid() || registry.process_id != OwnershipProcessId()) return false;
  std::lock_guard<std::mutex> guard(registry.mutex);
  if (issuing_ || transition_started_) return false;
  if (registry_key().empty()) return false;
  auto& entry = registry.leases[registry_key()];
  if (!entry.expired()) return false;
  entry = self;
  accepting_ = true;
  issuing_ = true;
  return true;
}

std::shared_ptr<RouteOwnershipLease> RouteOwnershipLease::Borrow(
    const std::string& route_path) {
  auto& registry = LeaseRegistry();
  if (registry.process_id != OwnershipProcessId()) return {};
  std::lock_guard<std::mutex> guard(registry.mutex);
  const auto entry = registry.leases.find(route_path);
  if (entry == registry.leases.end()) return {};
  auto lease = entry->second.lock();
  if (!lease || !lease->accepting_ || !lease->valid()) return {};
  return PinBorrowLocked(lease);
}


void RouteOwnershipLease::Withdraw() {
  auto& registry = LeaseRegistry();
  if (owner_pid_ != OwnershipProcessId() ||
      registry.process_id != OwnershipProcessId()) return;
  std::lock_guard<std::mutex> guard(registry.mutex);
  accepting_ = false;
  issuing_ = false;
  if (drain_signal_ && !drain_signal_->changed.NotifyAll()) std::terminate();
  const auto entry = registry.leases.find(registry_key());
  if (entry != registry.leases.end() && entry->second.lock().get() == this)
    registry.leases.erase(entry);
}

#ifdef _WIN32
std::shared_ptr<RouteOwnershipLease> RouteOwnershipLease::BorrowAlias(
    const std::string& path, bool* native_owned) {
  if (native_owned) *native_owned = false;
  auto& registry = LeaseRegistry();
  if (registry.process_id != OwnershipProcessId()) return {};
  HANDLE requested_file = ::CreateFileA(path.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (requested_file == INVALID_HANDLE_VALUE) return {};
  FILE_ID_INFO requested{};
  const DWORD error = detail::WindowsDataFileIdentity(requested_file, &requested);
  (void)::CloseHandle(requested_file);
  if (error != ERROR_SUCCESS) return {};
  std::lock_guard<std::mutex> guard(registry.mutex);
  for (const auto& entry : registry.leases) {
    auto lease = entry.second.lock();
    if (!lease || !lease->data_handle_) continue;
    FILE_ID_INFO held{};
    if (detail::WindowsDataFileIdentity(static_cast<HANDLE>(lease->data_handle_), &held) !=
            ERROR_SUCCESS || !detail::WindowsSameDataFile(requested, held)) continue;
    // S1b: a native-owned inode is refused to a legacy-mode open, never borrowed
    // (also while the native owner withdraws: it still holds the file).
    if (lease->native_data_file()) {
      if (native_owned) *native_owned = true;
      return {};
    }
    if (lease->accepting_ && lease->valid()) return PinBorrowLocked(lease);
  }
  return {};
}

std::uint32_t RouteOwnershipLease::BindDataFile(void* file) {
  auto& registry = LeaseRegistry();
  if (!may_bind() || registry.process_id != OwnershipProcessId()) return ERROR_ACCESS_DENIED;
  std::lock_guard<std::mutex> guard(registry.mutex);
  FILE_ID_INFO requested{};
  const DWORD error = detail::WindowsDataFileIdentity(static_cast<HANDLE>(file), &requested);
  if (error != ERROR_SUCCESS) return error;
  if (data_handle_) {
    FILE_ID_INFO held{};
    const DWORD held_error = detail::WindowsDataFileIdentity(static_cast<HANDLE>(data_handle_), &held);
    if (held_error != ERROR_SUCCESS) return held_error;
    return detail::WindowsSameDataFile(requested, held) ? ERROR_SUCCESS : ERROR_FILE_INVALID;
  }
  // Reopen the actual file object, never its mutable pathname. Lock the
  // retained handle itself so closing the creator cannot release this lock.
  const bool writing=storage_access_==RouteStorageAccess::read_write;
  HANDLE retained = ::ReOpenFile(static_cast<HANDLE>(file), writing?(GENERIC_READ|GENERIC_WRITE):GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
  if (retained == INVALID_HANDLE_VALUE) return ::GetLastError();
  const DWORD locked = detail::WindowsLockDataFile(retained);
  if (locked != ERROR_SUCCESS) {
    (void)::CloseHandle(retained);
    return locked;
  }
  if(writing) {
    HANDLE observer=nullptr;
    if(!::DuplicateHandle(::GetCurrentProcess(),retained,::GetCurrentProcess(),&observer,
        GENERIC_READ,FALSE,0)) {
      const auto duplicate_error=::GetLastError();::CloseHandle(retained);return duplicate_error;
    }
    data_handle_=observer;write_data_handle_=retained;
  }else data_handle_ = retained;
  return ERROR_SUCCESS;
}

std::uint32_t RouteOwnershipLease::AcquireDataFile(const std::string& path) {
  HANDLE file = ::CreateFileA(path.c_str(), storage_access_==RouteStorageAccess::read_write?
      (GENERIC_READ|GENERIC_WRITE):GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    // Missing primary permits a pathname reservation, not an engine open.
    return error == ERROR_FILE_NOT_FOUND&&storage_access_==RouteStorageAccess::read_only&&
           !native_data_file()?ERROR_SUCCESS:error;
  }
  const ProvisionalHandleCleanup cleanup{[file]() noexcept {(void)::CloseHandle(file);}};
  return BindDataFile(file);
}
#else
std::shared_ptr<RouteOwnershipLease> RouteOwnershipLease::BorrowAlias(
    const std::string& path, bool* native_owned) {
  if (native_owned) *native_owned = false;
  auto& registry = LeaseRegistry();
  if (registry.process_id != OwnershipProcessId()) return {};
  struct stat requested{};
  if (::stat(path.c_str(), &requested) != 0 || !S_ISREG(requested.st_mode)) return {};
  std::lock_guard<std::mutex> guard(registry.mutex);
  for (const auto& entry : registry.leases) {
    auto lease = entry.second.lock();
    if (!lease || lease->data_fd_ < 0) continue;
    struct stat held{};
    if (::fstat(lease->data_fd_, &held) != 0 ||
        requested.st_dev != held.st_dev || requested.st_ino != held.st_ino) continue;
    // S1b: a native-owned inode is refused to a legacy-mode open, never borrowed
    // (also while the native owner withdraws: it still holds the flock).
    if (lease->native_data_file()) {
      if (native_owned) *native_owned = true;
      return {};
    }
    if (lease->accepting_ && lease->valid()) return PinBorrowLocked(lease);
  }
  return {};
}

int RouteOwnershipLease::BindDataFile(int fd,int initial_writer_fd) {
  auto& registry = LeaseRegistry();
  if (!may_bind() || registry.process_id != OwnershipProcessId()) return EPERM;
  std::lock_guard<std::mutex> guard(registry.mutex);
  struct stat requested{};
  if (::fstat(fd, &requested) != 0) return errno;
  if (!S_ISREG(requested.st_mode)) return EINVAL;
  if (data_fd_ >= 0) {
    struct stat held{};
    if (::fstat(data_fd_, &held) != 0) return errno;
    // A name match or a prior stat is insufficient: validate the opened inode
    // before any read, write or truncate, including after pathname replacement.
    return requested.st_dev == held.st_dev && requested.st_ino == held.st_ino
        ? 0 : ESTALE;
  }
  const bool writing=storage_access_==RouteStorageAccess::read_write;
  if(writing) {
    if(initial_writer_fd<0)return EBADF;
    struct stat writable{};
    if(::fstat(initial_writer_fd,&writable)!=0)return errno;
    if(!S_ISREG(writable.st_mode)||requested.st_dev!=writable.st_dev||requested.st_ino!=writable.st_ino)
      return ESTALE;
    const int access=::fcntl(initial_writer_fd,F_GETFL);
    if(access<0)return errno;
    if((access&O_ACCMODE)!=O_RDWR)return EACCES;
  }
  const int locked = LockDataFile(fd);
  if (locked != 0) return locked;
#ifdef F_DUPFD_CLOEXEC
  const int retained = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
  if (retained < 0) return errno;
#else
  const int retained = ::dup(fd);
  if (retained < 0) return errno;
  if (::fcntl(retained, F_SETFD, FD_CLOEXEC) != 0) {
    const int error = errno;
    (void)::close(retained);
    return error;
  }
#endif
  int writable=-1;
  if(writing) {
#ifdef F_DUPFD_CLOEXEC
    writable=::fcntl(initial_writer_fd,F_DUPFD_CLOEXEC,0);
#else
    writable=::dup(initial_writer_fd);
    if(writable>=0&&::fcntl(writable,F_SETFD,FD_CLOEXEC)!=0) {
      const int error=errno;::close(writable);::close(retained);return error;
    }
#endif
    if(writable<0){const int error=errno;::close(retained);return error;}
  }
  if (native_data_file()) {
    // SB_NATIVE_DATA_FILE_OWNERSHIP: keyed by the flocked inode (see
    // registry_key()). Never ends in .sb.route.owner.lock, so no destructor
    // path can mistake it for a lock file to unlink.
    try {
      native_registry_key_ = "sb.native.data_file:" + std::to_string(requested.st_dev) + ":" +
                             std::to_string(requested.st_ino);
    } catch (...) {
      (void)::close(retained);
      if (writable >= 0) (void)::close(writable);
      return ENOMEM;
    }
  }
  data_fd_ = retained;write_data_fd_=writable;
  return 0;
}

int RouteOwnershipLease::AcquireDataFile(const std::string& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | FileOpenCloexecFlag());
  // A missing primary may reserve a pathname only on the legacy path; native
  // ownership IS the data-file lock, so there is nothing to own without a file.
  if (fd < 0) return errno == ENOENT&&storage_access_==RouteStorageAccess::read_only&&
                     !native_data_file()?0:errno;
  const ProvisionalHandleCleanup read_cleanup{[fd]() noexcept {(void)::close(fd);}};
  int writable=-1;
  const ProvisionalHandleCleanup write_cleanup{[&writable]() noexcept {
    if(writable>=0)(void)::close(writable);
  }};
  if(storage_access_==RouteStorageAccess::read_write) {
    writable=::open(path.c_str(),O_RDWR|O_NONBLOCK|FileOpenCloexecFlag());
    if(writable<0)return errno;
  }
  // The registry lock can throw before retention. Both actual provisional
  // descriptors must still close; a failed admission owns no primary handles.
  return BindDataFile(fd,writable);
}
#endif

FileDevice::FileDevice() = default;

struct FileDevice::MetricContext {
  core::platform::Uuid database,filespace,node;
  std::string role,device_class;
};

namespace {
BoundedIoError BoundedExtentError(u64 offset, usize bytes) noexcept {
  // Preserve the public stream limits and also validate the native offset type
  // before narrowing (off_t need not have the same width on every platform).
  u64 maximum = static_cast<u64>(std::numeric_limits<std::streamoff>::max());
#ifndef _WIN32
  maximum = std::min(maximum, static_cast<u64>(std::numeric_limits<off_t>::max()));
#endif
  if (offset > maximum) return BoundedIoError::offset_overflow;
  if (bytes > static_cast<u64>(std::numeric_limits<std::streamsize>::max()))
    return BoundedIoError::count_overflow;
  if (bytes > maximum - offset) return BoundedIoError::extent_overflow;
  return BoundedIoError::none;
}
struct IoMessage { const char* code; const char* key; };
IoMessage BoundedIoMessage(const BoundedIoResult& r) noexcept {
  switch (r.error) {
    case BoundedIoError::none: return {"", ""};
    case BoundedIoError::not_open:
      return r.operation == BoundedIoOperation::size
        ? IoMessage{"SB-STORAGE-DISK-SIZE-NOT-OPEN", "storage.disk.size_not_open"}
        : IoMessage{"SB-STORAGE-DISK-NOT-OPEN", "storage.disk.not_open"};
    case BoundedIoError::null_buffer:
      return r.operation == BoundedIoOperation::read
        ? IoMessage{"SB-STORAGE-DISK-READ-BUFFER-NULL", "storage.disk.read_buffer_null"}
        : IoMessage{"SB-STORAGE-DISK-WRITE-BUFFER-NULL", "storage.disk.write_buffer_null"};
    case BoundedIoError::read_only:
      return {"SB-STORAGE-DISK-WRITE-READ-ONLY", "storage.disk.write_read_only"};
    case BoundedIoError::offset_overflow:
      return {"SB-STORAGE-DISK-OFFSET-CONVERSION-OVERFLOW", "storage.disk.offset_conversion_overflow"};
    case BoundedIoError::count_overflow:
      return {"SB-STORAGE-DISK-BYTE-COUNT-CONVERSION-OVERFLOW", "storage.disk.byte_count_conversion_overflow"};
    case BoundedIoError::extent_overflow:
      return {"SB-STORAGE-DISK-EXTENT-OVERFLOW", "storage.disk.extent_overflow"};
    default: break;
  }
  switch (r.operation) {
    case BoundedIoOperation::read: return {"SB-STORAGE-DISK-READ-SHORT", "storage.disk.read_short"};
    case BoundedIoOperation::write: return {"SB-STORAGE-DISK-WRITE-FAILED", "storage.disk.write_failed"};
    case BoundedIoOperation::sync: return {"SB-STORAGE-DISK-SYNC-FAILED", "storage.disk.sync_failed"};
    case BoundedIoOperation::size: return {"SB-STORAGE-DISK-SIZE-FAILED", "storage.disk.size_failed"};
  }
  return {"SB-STORAGE-DISK-WRITE-FAILED", "storage.disk.write_failed"};
}
void IncrementSaturating(std::atomic<u64>& counter) noexcept {
  auto value = counter.load(std::memory_order_relaxed);
  while (value != std::numeric_limits<u64>::max() &&
         !counter.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) {}
}
} // namespace

BoundedIoError CheckFileDeviceExtentNative(u64 offset, usize bytes) noexcept {
  return BoundedExtentError(offset, bytes);
}

IoResult RenderBoundedIoResult(const BoundedIoResult& receipt, const std::string& path) {
  IoResult result;
  result.status = receipt.ok() ? DiskOkStatus() : DiskErrorStatus();
  result.bytes_transferred = receipt.bytes_transferred;
  if (!receipt.ok()) {
    const auto message = BoundedIoMessage(receipt);
    result.diagnostic = MakeDiagnostic(result.status.code, result.status.severity,
      result.status.subsystem, message.code, message.key,
      {{"path", path}, {"offset", std::to_string(receipt.offset)},
       {"requested_bytes", std::to_string(receipt.requested_bytes)},
       {"bytes_transferred", std::to_string(receipt.bytes_transferred)},
       {"native_error", std::to_string(receipt.native_error)},
       {"native_attempted", receipt.native_attempted ? "true" : "false"}},
      {}, "storage.disk");
  }
  return result;
}

BoundedIoResult FileDevice::BoundedIoBatch::ReadAt(u64 offset, void* buffer, usize bytes) {
  return Run(BoundedIoOperation::read, offset, buffer, nullptr, bytes);
}
// SEARCH_KEY: SB_TEST_DEVICE_WRITE_FAULT (declared in disk_device.hpp).
namespace {
#if defined(SCRATCHBIRD_ENABLE_TEST_DEVICE_WRITE_FAULTS)
std::atomic<bool> g_test_write_fault_armed{false};
std::mutex g_test_write_fault_mutex;
std::filesystem::path g_test_write_fault_path;
#endif

// Identity, not spelling: stat-based, so it opens nothing.
bool TestWriteFaultArmedFor(const std::string& path) {
#if defined(SCRATCHBIRD_ENABLE_TEST_DEVICE_WRITE_FAULTS)
  if (!g_test_write_fault_armed.load(std::memory_order_acquire) || path.empty()) return false;
  std::lock_guard<std::mutex> guard(g_test_write_fault_mutex);
  std::error_code ec;
  return std::filesystem::equivalent(path, g_test_write_fault_path, ec) && !ec;
#else
  (void)path;
  return false;
#endif
}
}  // namespace

bool ArmTestDeviceWriteFault(const std::string& path) {
#if defined(SCRATCHBIRD_ENABLE_TEST_DEVICE_WRITE_FAULTS)
  std::error_code ec;
  if (path.empty() || !std::filesystem::exists(path, ec) || ec) return false;
  std::lock_guard<std::mutex> guard(g_test_write_fault_mutex);
  g_test_write_fault_path = path;
  g_test_write_fault_armed.store(true, std::memory_order_release);
  return true;
#else
  (void)path;
  return false;
#endif
}

void DisarmTestDeviceWriteFault() {
#if defined(SCRATCHBIRD_ENABLE_TEST_DEVICE_WRITE_FAULTS)
  std::lock_guard<std::mutex> guard(g_test_write_fault_mutex);
  g_test_write_fault_armed.store(false, std::memory_order_release);
  g_test_write_fault_path.clear();
#endif
}

BoundedIoResult FileDevice::BoundedIoBatch::WriteAt(u64 offset, const void* buffer, usize bytes) {
  return Run(BoundedIoOperation::write, offset, nullptr, buffer, bytes);
}
BoundedIoResult FileDevice::BoundedIoBatch::Sync() {
  return Run(BoundedIoOperation::sync, 0, nullptr, nullptr, 0);
}
BoundedIoResult FileDevice::BoundedIoBatch::Size() {
  return Run(BoundedIoOperation::size, 0, nullptr, nullptr, 0);
}
BoundedIoResult FileDevice::BoundedIoBatch::Run(BoundedIoOperation operation,
    u64 offset, void* read_buffer, const void* write_buffer, usize bytes) {
  const auto guard = device_.AcquireOperationGuard();
  const auto start = Clock::now();
  BoundedIoResult r;
  r.operation = operation;
  r.offset = offset;
  r.requested_bytes = bytes;
#ifdef _WIN32
  const auto handle = device_.file_handle_;
  const bool opened = handle != nullptr;
#else
  const auto handle = device_.file_fd_;
  const bool opened = handle >= 0;
#endif
  const bool reading = operation == BoundedIoOperation::read;
  const bool writing = operation == BoundedIoOperation::write;
  if (!opened) r.error = BoundedIoError::not_open;
  else if (bytes && ((reading && !read_buffer) || (writing && !write_buffer)))
    r.error = BoundedIoError::null_buffer;
  else if (writing && device_.read_only_) r.error = BoundedIoError::read_only;
  else if (reading || writing) {
    r.error = BoundedExtentError(offset, bytes);
    if (r.ok() && bytes && writing && TestWriteFaultArmedFor(device_.path_)) {
      r.native_attempted = true;
      r.native_error = EIO;
      r.error = BoundedIoError::native_failure;
    } else if (r.ok() && bytes) {
      r.native_attempted = true;
      const bool success = reading
        ? NativeReadAt(handle, offset, read_buffer, bytes, &r.bytes_transferred, nullptr, &r.native_error)
        : NativeWriteAt(handle, offset, write_buffer, bytes, &r.bytes_transferred, nullptr, &r.native_error);
      if (!success) r.error = r.native_error ? BoundedIoError::native_failure : BoundedIoError::short_transfer;
    }
  } else if (operation == BoundedIoOperation::size) {
    r.native_attempted = true;
    if (!NativeFileSize(handle, &r.size_bytes, nullptr, &r.native_error))
      r.error = r.native_error ? BoundedIoError::native_failure : BoundedIoError::invalid_size;
  } else if (device_.read_only_) r.read_only_noop = true;
  else if (TestWriteFaultArmedFor(device_.path_)) {
    r.native_attempted = true;
    r.native_error = EIO;
    r.error = BoundedIoError::native_failure;
  } else {
    r.native_attempted = true;
#ifdef _WIN32
    r.synchronized = DurableSyncHandle(static_cast<HANDLE>(handle), nullptr, &r.native_error);
#else
    r.synchronized = DurableSyncFd(handle, nullptr, &r.native_error);
#endif
    if (!r.synchronized) r.error = BoundedIoError::native_failure;
  }
  if (count_ < samples_.size())
    samples_[count_++] = {device_.metric_context_, r, ElapsedMicros(start), opened};
  else IncrementSaturating(device_.rejected_io_latency_);
  return r;
}

FileDevice::BoundedIoBatch::~BoundedIoBatch() {
  namespace metrics = scratchbird::core::metrics;
  for (usize i = 0; i < count_; ++i) {
    const auto& sample = samples_[i];
    const auto& r = sample.receipt;
    if (!r.ok()) {
      try {
        const auto message = BoundedIoMessage(r);
        bool accepted = metrics::IncrementCounter("sb_storage_device_errors_total",
          metrics::Labels({{"component", "storage.disk"}, {"reason", message.code},
            {"device_class", sample.opened ? "file" : "unopened"}}), 1.0, "storage_disk").ok;
        if (sample.context && !sample.context->filespace.is_nil()) {
          const auto& c = *sample.context;
          accepted = metrics::RecordFilespaceDeviceError(message.code, c.database, c.filespace,
            c.node, c.role, c.device_class).ok && accepted;
        }
        if (r.error == BoundedIoError::read_only)
          accepted = metrics::IncrementCounter("sb_storage_device_policy_violations_total",
            metrics::Labels({{"component", "storage.disk"}, {"reason", "read_only_write_rejected"},
              {"unknown_page_policy", "reject_all"}, {"device_class", "file"}}), 1.0, "storage_disk").ok && accepted;
        if (!accepted) IncrementSaturating(device_.rejected_io_latency_);
      } catch (...) { IncrementSaturating(device_.failed_io_latency_); }
    }
    if (r.operation != BoundedIoOperation::size && (r.native_attempted || r.read_only_noop)) {
      const auto operation = r.operation == BoundedIoOperation::read ? LatencyOperation::read
        : r.operation == BoundedIoOperation::write ? LatencyOperation::write : LatencyOperation::sync;
      device_.PublishIoLatency(operation, sample.micros,
        r.read_only_noop ? "read_only_noop" : r.ok() ? "ok" : "error", sample.context, sample.opened);
    }
  }
}

void FileDevice::ObserveIoLatency(LatencyOperation operation,double micros,const char* result) noexcept {
  PublishIoLatency(operation,micros,result,metric_context_,!path_.empty());
}

void FileDevice::PublishIoLatency(LatencyOperation operation,double micros,const char* result,
    const std::shared_ptr<const MetricContext>& context,bool opened) noexcept {
  const auto increment=[](std::atomic<u64>& counter) noexcept {
    auto value=counter.load(std::memory_order_relaxed);
    while(value!=std::numeric_limits<u64>::max()&&
      !counter.compare_exchange_weak(value,value+1,std::memory_order_relaxed)){}
  };
  try {
    namespace metrics=scratchbird::core::metrics;
    const auto family=operation==LatencyOperation::read?"sb_storage_device_read_latency_microseconds":
      operation==LatencyOperation::write?"sb_storage_device_write_latency_microseconds":"sb_storage_fsync_latency_microseconds";
    const auto name=operation==LatencyOperation::read?"read_at":operation==LatencyOperation::write?"write_at":"sync";
    bool accepted=metrics::ObserveHistogram(family,metrics::Labels({{"component","storage.disk"},{"operation",name},
      {"result",result},{"device_class",opened?"file":"unopened"}}),micros,"storage_disk").ok;
    if(context&&!context->filespace.is_nil()){
      const auto observe=operation==LatencyOperation::read?metrics::ObserveFilespaceDeviceReadLatency:
        operation==LatencyOperation::write?metrics::ObserveFilespaceDeviceWriteLatency:metrics::ObserveFilespaceFsyncLatency;
      const auto scoped=observe(micros,context->database,context->filespace,context->node,context->role,context->device_class);
      accepted=scoped.ok&&accepted;
    }
    if(!accepted)increment(rejected_io_latency_);
  }catch(...){increment(failed_io_latency_);}
}

FileDevice::~FileDevice() {
  // A child may destroy inherited ownership, but must neither unlock the
  // parent's shared open-file description nor unlock an inherited thread guard.
  if (open_process_id_ && open_process_id_ != OwnershipProcessId())
    (void)route_owner_storage_guard_.release();
#ifdef _WIN32
  // SEARCH_KEY: SB_WINDOWS_OWNER_LOCK_FILE_RETAINED. Windows still keeps the
  // owner lock file on close; only POSIX removes it (SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE).
  // Owner direction 2026-10-30: the Windows team owns the Windows equivalent.
  if (file_handle_ != nullptr) {
    ::CloseHandle(static_cast<HANDLE>(file_handle_));
    file_handle_ = nullptr;
  }
  if (owner_lock_handle_ != nullptr) {
    ::CloseHandle(static_cast<HANDLE>(owner_lock_handle_));
    owner_lock_handle_ = nullptr;
  }
#else
  if (file_fd_ >= 0) {
    (void)::close(file_fd_);
    file_fd_ = -1;
  }
  if (owner_lock_fd_ >= 0) {
    // close-only: fork/dup can retain the same locked open-file description.
    // Only the process that acquired the lock removes its file; an inherited
    // copy must not unlink the parent's live lock.
    if (open_process_id_ == OwnershipProcessId())
      ReleaseRemovableOwnerLockFile(owner_lock_fd_, owner_lock_path_);
    else
      (void)::close(owner_lock_fd_);
    owner_lock_fd_ = -1;
  }
#endif
  // SEARCH_KEY: SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE
  // This used to retain the lock file, because a contender may already hold
  // the old inode open and unlinking would let later opens lock a different
  // inode. Owner direction 2026-10-30 is to remove it on close; that is safe
  // because every opener now verifies, after locking, that the path still
  // names the inode it locked (AcquireRemovableOwnerLockFile).
}

u64 FileDevice::SourceOwnershipProcessId() noexcept { return OwnershipProcessId(); }


bool FileDevice::AbandonInheritedSource() noexcept {
  if(!open_process_id_||open_process_id_==OwnershipProcessId())return false;
  // The native source abandons this object's inherited mutex/provider state
  // until child exec/exit. Close-only must not unlock parent's descriptions.
  (void)route_owner_storage_guard_.release();
#ifdef _WIN32
  if(file_handle_!=nullptr){::CloseHandle(static_cast<HANDLE>(file_handle_));file_handle_=nullptr;}
  if(owner_lock_handle_!=nullptr){::CloseHandle(static_cast<HANDLE>(owner_lock_handle_));owner_lock_handle_=nullptr;}
#else
  if(file_fd_>=0){(void)::close(file_fd_);file_fd_=-1;}
  if(owner_lock_fd_>=0){(void)::close(owner_lock_fd_);owner_lock_fd_=-1;}
#endif
  native_data_file_owner_ = false;
  forced_ordered_writes_.store(false, std::memory_order_release);
  // Qualified route teardown is itself process-aware and close-only. Drop the
  // private route pin rather than retaining its duplicate OS handles to exit.
  route_owner_lease_.reset();
  return true;
}

bool FileDevice::CanAdoptIndependentSource() const noexcept {
  return open_process_id_ == OwnershipProcessId() &&
         open_thread_id_ == std::this_thread::get_id() &&
         owner_lock_held_ && owner_lock_exclusive_ && !route_owner_lease_ &&
         route_owner_storage_guard_.owns_lock();
}

IoResult FileDevice::Open(std::string path, FileOpenMode mode, DatabaseFileOwnership ownership) {
  const auto operation_guard = AcquireOperationGuard();
  if (is_open()) {
    return MakeIoError("SB-STORAGE-DISK-ALREADY-OPEN",
                       "storage.disk.already_open",
                       path);
  }
  // SB_NATIVE_DATA_FILE_OWNERSHIP: the data-file flock is the only authority.
  const bool native_ownership = ownership == DatabaseFileOwnership::native_data_file;
  if (!native_ownership && ownership != DatabaseFileOwnership::legacy_lock_files) {
    return MakeIoError("SB-STORAGE-DISK-OWNERSHIP-MODE-INVALID",
                       "storage.disk.ownership_mode_invalid", path);
  }
#ifdef _WIN32
  // TODO(Windows storage team, SB_WINDOWS_OWNER_LOCK_FILE_RETAINED): the native
  // equivalent is an exclusive share-mode / LockFileEx handle on the data file
  // with no .sb.owner.lock. Refuse rather than fall back to lock files.
  if (native_ownership) {
    return MakeIoError("SB-STORAGE-DISK-NATIVE-OWNERSHIP-UNSUPPORTED-PLATFORM",
                       "storage.disk.native_ownership_unsupported_platform", path);
  }
#endif

  const bool read_only_open = mode == FileOpenMode::open_existing_read_only;
  bool created_new_file = false;
  if ((mode == FileOpenMode::open_existing ||
       mode == FileOpenMode::open_existing_read_only) &&
      !std::filesystem::exists(path)) {
    return MakeIoError("SB-STORAGE-DISK-OPEN-MISSING",
                       "storage.disk.open_missing",
                       path);
  }

  // Borrow linearizes admission with owner withdrawal and immediately pins
  // both native handles, including while an admitted open waits locally.
  // A native-ownership open never borrows: it is an independent owner or
  // nothing, so a fresh in-process path-open of an owned file is refused.
  std::shared_ptr<RouteOwnershipLease> route_owner_lease;
  if (!native_ownership) {
    route_owner_lease = RouteOwnershipLease::Borrow(path + ".sb.route.owner.lock");
    if (!route_owner_lease) {
      // SB_NATIVE_DATA_FILE_OWNERSHIP (slice step S1b): a legacy-mode open never
      // borrows or co-owns a natively owned file. Refuse here, before any route
      // probe or .sb.owner.lock is touched; the refusal names no incumbent (Q94).
      bool native_owned = false;
      route_owner_lease = RouteOwnershipLease::BorrowAlias(path, &native_owned);
      if (native_owned) {
        return MakeIoError("SB-STORAGE-DISK-DATA-OWNER-LOCK-HELD",
                           "storage.disk.data_owner_lock_held",
                           path + ":native_data_file_owned");
      }
    }
  }
  const bool route_owned_by_current_process = static_cast<bool>(route_owner_lease);
  // OWNER_LOCK: only a live process-local pin on actual OS handles may bypass
  // independent locking. Sidecar PID/endpoint text is discovery data only.
  if (!route_owner_lease && !native_ownership) {
    std::string route_owner_lock_detail;
    if (ProbeRouteOwnerLock(path, &route_owner_lock_detail) ==
        RouteOwnerProbeResult::kHeldByOtherProcess) {
      return MakeIoError("SB-STORAGE-DISK-ROUTE-OWNER-LOCK-HELD",
                         "storage.disk.route_owner_lock_held",
                         route_owner_lock_detail);
    }
  }

  // Refuse foreign/inherited ownership before touching a possibly inherited
  // local serialization mutex. Nested admitted readers remain serialized.
  std::unique_lock<std::recursive_mutex> route_owner_storage_guard =
      AcquireRouteOwnedStorageGuard(path);
  const std::string prospective_owner_lock_path = path + ".sb.owner.lock";
#ifdef _WIN32
  std::string owner_lock_open_detail;
  void* prospective_owner_lock_handle = nullptr;
  if (!route_owned_by_current_process) {
    bool owner_lock_held = false;
    prospective_owner_lock_handle =
        OpenOwnerLockFile(prospective_owner_lock_path,
                          read_only_open,
                          &owner_lock_held,
                          &owner_lock_open_detail);
    if (prospective_owner_lock_handle == nullptr) {
      if (owner_lock_held) {
        return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-HELD",
                           "storage.disk.owner_lock_held",
                           prospective_owner_lock_path + ":" +
                               owner_lock_open_detail);
      }
      return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-OPEN-FAILED",
                         "storage.disk.owner_lock_open_failed",
                         prospective_owner_lock_path + ":" +
                             owner_lock_open_detail);
    }
  }
  auto release_owner_lock = [&]() {
    if (prospective_owner_lock_handle != nullptr) {
      ::CloseHandle(static_cast<HANDLE>(prospective_owner_lock_handle));
      prospective_owner_lock_handle = nullptr;
    }
  };
#else
  int prospective_owner_lock_fd = -1;
  if (!route_owned_by_current_process && !native_ownership) {
    // Every independent open requires exclusive process ownership, even when
    // data access is read-only. Owner-internal opens use the route guard above.
    // SEARCH_KEY: SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE -- acquire through the
    // shared protocol so removal on close cannot split ownership.
    const auto acquired = AcquireRemovableOwnerLockFile(
        prospective_owner_lock_path,
        (read_only_open ? 0 : ForcedOrderedWriteOpenFlag()) | FileOpenCloexecFlag());
    if (!acquired.ok()) {
      if (acquired.held_by_other) {
        return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-HELD",
                           "storage.disk.owner_lock_held",
                           prospective_owner_lock_path);
      }
      return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-OPEN-FAILED",
                         "storage.disk.owner_lock_open_failed",
                         prospective_owner_lock_path + ":" + std::strerror(acquired.error));
    }
    prospective_owner_lock_fd = acquired.fd;
  }
  auto release_owner_lock = [&]() {
    if (prospective_owner_lock_fd >= 0) {
      // A failed open leaves no lock file behind either.
      ReleaseRemovableOwnerLockFile(prospective_owner_lock_fd,
                                    prospective_owner_lock_path);
      prospective_owner_lock_fd = -1;
    }
  };
#endif

  const ProvisionalHandleCleanup owner_cleanup{release_owner_lock};
#ifdef _WIN32
  bool create_exists = false;
  std::string open_detail;
  void* prospective_file_handle = OpenDataFileHandle(path,
                                                     mode,
                                                     read_only_open,
                                                     &created_new_file,
                                                     &create_exists,
                                                     &open_detail);
  if (prospective_file_handle == nullptr) {
    release_owner_lock();
    if (create_exists) {
      return MakeIoError("SB-STORAGE-DISK-CREATE-EXISTS",
                         "storage.disk.create_exists",
                         path);
    }
    return MakeIoError(mode == FileOpenMode::open_existing ||
                               mode == FileOpenMode::open_existing_read_only
                           ? "SB-STORAGE-DISK-OPEN-FAILED"
                           : "SB-STORAGE-DISK-CREATE-FAILED",
                       mode == FileOpenMode::open_existing ||
                               mode == FileOpenMode::open_existing_read_only
                           ? "storage.disk.open_failed"
                           : "storage.disk.create_failed",
                       path + ":" + open_detail);
  }
  auto release_file_handle = [&]() {
    if (prospective_file_handle != nullptr) {
      (void)CloseDataFileHandle(prospective_file_handle, nullptr);
      prospective_file_handle = nullptr;
    }
  };
  const ProvisionalHandleCleanup data_cleanup{release_file_handle};
  const DWORD data_owner_error = route_owner_lease
      ? route_owner_lease->BindDataFile(prospective_file_handle)
      : detail::WindowsLockDataFile(static_cast<HANDLE>(prospective_file_handle));
  if (data_owner_error != ERROR_SUCCESS) {
    release_file_handle();
    release_owner_lock();
    const bool conflict = WindowsSharingConflict(data_owner_error);
    return MakeIoError(conflict ? "SB-STORAGE-DISK-DATA-OWNER-LOCK-HELD"
                                : "SB-STORAGE-DISK-DATA-OWNER-LOCK-FAILED",
                       conflict ? "storage.disk.data_owner_lock_held"
                                : "storage.disk.data_owner_lock_failed",
                       path + ":" + WindowsLastErrorText(data_owner_error));
  }
  if (mode == FileOpenMode::create_or_truncate) {
    LARGE_INTEGER zero{};
    if (!::SetFilePointerEx(static_cast<HANDLE>(prospective_file_handle), zero, nullptr, FILE_BEGIN) ||
        !::SetEndOfFile(static_cast<HANDLE>(prospective_file_handle))) {
      const DWORD error = ::GetLastError();
      release_file_handle();
      release_owner_lock();
      return MakeIoError("SB-STORAGE-DISK-TRUNCATE-FAILED", "storage.disk.truncate_failed",
                         path + ":" + WindowsLastErrorText(error));
    }
  }
#else
  bool create_exists = false;
  std::string open_detail;
  int prospective_file_fd = OpenDataFileHandle(path,
                                               mode,
                                               read_only_open,
                                               &created_new_file,
                                               &create_exists,
                                               &open_detail);
  if (prospective_file_fd < 0) {
    release_owner_lock();
    if (create_exists) {
      return MakeIoError("SB-STORAGE-DISK-CREATE-EXISTS",
                         "storage.disk.create_exists",
                         path);
    }
    return MakeIoError(mode == FileOpenMode::open_existing ||
                               mode == FileOpenMode::open_existing_read_only
                           ? "SB-STORAGE-DISK-OPEN-FAILED"
                           : "SB-STORAGE-DISK-CREATE-FAILED",
                       mode == FileOpenMode::open_existing ||
                               mode == FileOpenMode::open_existing_read_only
                           ? "storage.disk.open_failed"
                           : "storage.disk.create_failed",
                       path + ":" + open_detail);
  }
  auto release_file_handle = [&]() {
    if (prospective_file_fd >= 0) {
      (void)CloseDataFileHandle(prospective_file_fd, nullptr);
      prospective_file_fd = -1;
    }
  };
  const ProvisionalHandleCleanup data_cleanup{release_file_handle};
  const int data_owner_error = route_owner_lease
      ? route_owner_lease->BindDataFile(prospective_file_fd)
      : LockDataFile(prospective_file_fd);
  if (data_owner_error != 0) {
    release_file_handle();
    release_owner_lock();
    const bool conflict = data_owner_error == EWOULDBLOCK || data_owner_error == EAGAIN;
    return MakeIoError(conflict ? "SB-STORAGE-DISK-DATA-OWNER-LOCK-HELD"
                                : "SB-STORAGE-DISK-DATA-OWNER-LOCK-FAILED",
                       conflict ? "storage.disk.data_owner_lock_held"
                                : "storage.disk.data_owner_lock_failed",
                       path + ":" + std::strerror(data_owner_error));
  }
  if (mode == FileOpenMode::create_or_truncate && ::ftruncate(prospective_file_fd, 0) != 0) {
    const int error = errno;
    release_file_handle();
    release_owner_lock();
    return MakeIoError("SB-STORAGE-DISK-TRUNCATE-FAILED", "storage.disk.truncate_failed",
                       path + ":" + std::strerror(error));
  }
#endif

  if (!read_only_open && !route_owned_by_current_process && !native_ownership) {
#ifdef _WIN32
    const std::string lock_payload =
        "scratchbird.owner.lock.v1\npath=" + path + "\nmode=exclusive\n";
    std::string lock_write_detail;
    if (!WriteOwnerLockPayload(prospective_owner_lock_handle,
                               lock_payload,
                               &lock_write_detail)) {
      release_file_handle();
      release_owner_lock();
      return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-WRITE-FAILED",
                         "storage.disk.owner_lock_write_failed",
                         prospective_owner_lock_path + ":" +
                             lock_write_detail);
    }
    std::string lock_sync_detail;
    if (!DurableSyncHandle(static_cast<HANDLE>(prospective_owner_lock_handle),
                           &lock_sync_detail)) {
      release_file_handle();
      release_owner_lock();
      if (created_new_file) {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
      }
      return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-SYNC-FAILED",
                         "storage.disk.owner_lock_sync_failed",
                         prospective_owner_lock_path + ":" + lock_sync_detail);
    }
#else
    if (::ftruncate(prospective_owner_lock_fd, 0) != 0) {
      release_file_handle();
      release_owner_lock();
      return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-WRITE-FAILED",
                         "storage.disk.owner_lock_write_failed",
                         prospective_owner_lock_path);
    }
    const std::string lock_payload = "scratchbird.owner.lock.v1\npath=" + path + "\nmode=exclusive\n";
    const ssize_t written = ::write(prospective_owner_lock_fd, lock_payload.data(), lock_payload.size());
    if (written < 0 || static_cast<std::size_t>(written) != lock_payload.size()) {
      release_file_handle();
      release_owner_lock();
      return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-WRITE-FAILED",
                         "storage.disk.owner_lock_write_failed",
                         prospective_owner_lock_path);
    }
    std::string lock_sync_detail;
    if (!DurableSyncFd(prospective_owner_lock_fd, &lock_sync_detail)) {
      release_file_handle();
      release_owner_lock();
      if (created_new_file) {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
      }
      return MakeIoError("SB-STORAGE-DISK-OWNER-LOCK-SYNC-FAILED",
                         "storage.disk.owner_lock_sync_failed",
                         prospective_owner_lock_path + ":" + lock_sync_detail);
    }
#endif
  }

  if (created_new_file) {
    std::string parent_sync_detail;
    if (!DurableSyncParentDirectory(path, &parent_sync_detail)) {
      release_file_handle();
      release_owner_lock();
      std::error_code ignored;
      std::filesystem::remove(path, ignored);
      return MakeIoError("SB-STORAGE-DISK-PARENT-SYNC-FAILED",
                         "storage.disk.parent_sync_failed",
                         path + ":" + parent_sync_detail);
    }
  }

  path_ = std::move(path);
  owner_lock_path_ = route_owned_by_current_process || native_ownership
      ? std::string{} : prospective_owner_lock_path;
  route_owner_lease_ = std::move(route_owner_lease);
  route_owner_storage_guard_ = std::move(route_owner_storage_guard);
  open_process_id_ = OwnershipProcessId();
  open_thread_id_ = std::this_thread::get_id();
#ifdef _WIN32
  file_handle_ = prospective_file_handle;
  prospective_file_handle = nullptr;
  owner_lock_handle_ = prospective_owner_lock_handle;
  prospective_owner_lock_handle = nullptr;
#else
  file_fd_ = prospective_file_fd;
  prospective_file_fd = -1;
  owner_lock_fd_ = prospective_owner_lock_fd;
  prospective_owner_lock_fd = -1;
#endif
  read_only_ = read_only_open;
#ifdef _WIN32
  forced_ordered_writes_.store(HandleHasForcedOrderedWrites(!read_only_open), std::memory_order_release);
#else
  forced_ordered_writes_.store(!read_only_open && DescriptorHasForcedOrderedWrites(file_fd_),
                               std::memory_order_release);
#endif
  owner_lock_held_ = !route_owned_by_current_process;
  owner_lock_exclusive_ = !route_owned_by_current_process;
  native_data_file_owner_ = native_ownership;
  capabilities_.write_at = !read_only_;
#if defined(_WIN32) || defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
  capabilities_.extent_preallocation = !read_only_;
#else
  capabilities_.extent_preallocation = false;
#endif
  if (metric_device_class_.empty()) {
    metric_device_class_ = "file";
  }
  (route_owned_by_current_process ? PathOpensWithRouteOwner() : PathOpensWithoutRouteOwner())
      .fetch_add(1, std::memory_order_relaxed);
  IoResult result;
  result.status = DiskOkStatus();
  return result;
}

FileDevicePathOpenObservation ObserveFileDevicePathOpens() noexcept {
  FileDevicePathOpenObservation observation;
  observation.opens_without_route_owner = PathOpensWithoutRouteOwner().load(std::memory_order_relaxed);
  observation.opens_with_route_owner = PathOpensWithRouteOwner().load(std::memory_order_relaxed);
  observation.served_opens = ServedDeviceOpens().load(std::memory_order_relaxed);
  return observation;
}

IoResult FileDevice::OpenServed(const std::shared_ptr<RouteOwnershipLease>& owner,
                                std::string database_path,
                                FileOpenMode mode) {
  const auto operation_guard = AcquireOperationGuard();
  if (is_open()) {
    return MakeIoError("SB-STORAGE-DISK-ALREADY-OPEN", "storage.disk.already_open", path_);
  }
  const bool writing = mode == FileOpenMode::open_existing;
  if (!writing && mode != FileOpenMode::open_existing_read_only) {
    return MakeIoError("SB-STORAGE-DISK-SERVED-MODE-UNSUPPORTED",
                       "storage.disk.served_mode_unsupported", database_path);
  }
  if (!owner || database_path.empty()) {
    return MakeIoError("SB-STORAGE-DISK-SERVED-OWNER-REQUIRED",
                       "storage.disk.served_owner_required", database_path);
  }
#ifdef _WIN32
  // The Windows equivalent (DuplicateHandle + file-id identity) belongs to the
  // Windows storage owner; refuse rather than fall back to a path open.
  return MakeIoError("SB-STORAGE-DISK-SERVED-UNSUPPORTED-PLATFORM",
                     "storage.disk.served_unsupported_platform", database_path);
#else
  auto& registry = LeaseRegistry();
  if (owner->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId()) {
    return MakeIoError("SB-STORAGE-DISK-SERVED-WRONG-PROCESS",
                       "storage.disk.served_wrong_process", database_path);
  }
  std::shared_ptr<RouteOwnershipLease> pin;
  int duplicate = -1;
  const char* refusal = nullptr;
  bool native_lease = false;
  bool native_write_refused = false;
  {
    std::lock_guard<std::mutex> guard(registry.mutex);
    // BorrowPin's destructor takes this mutex: duplicate before pinning and
    // let every failure drop the pin only after the guard is released.
    // S3c (plan 38 2e, owner Q239 = 1, 2026-11-19). A native data-file lease is
    // never "withdrawn" by custody: BeginNativeSourceTransition clears accepting_
    // to stop LEGACY borrowing, but the lease keeps issuing read-only served
    // duplicates of its retained descriptor for as long as it issues (Withdraw,
    // the ownership release, still refuses). Writes only ever go through the
    // loop thread's custody operation, so a writable served open of a native
    // lease is refused whatever the custody state. A reader never waits on a
    // writer: no counted borrow (the drain does not wait for it) and no path
    // serialization guard below. Legacy leases are unchanged.
    // (Was: every served open, native included, was refused "withdrawn" once custody began.)
    native_lease = owner->native_data_file();
    if (native_lease && writing) {
      native_write_refused = true;
    } else if (native_lease ? (!owner->issuing_ || !owner->valid())
                            : (!owner->accepting_ || !owner->issuing_ || !owner->valid())) {
      refusal = "withdrawn";
    } else if (writing && owner->storage_access_ != RouteStorageAccess::read_write) {
      refusal = "writable_not_requested";
    } else {
      const int original = writing ? owner->write_data_fd_ : owner->data_fd_;
      if (original < 0) {
        refusal = "primary_not_bound";
      } else {
#ifdef F_DUPFD_CLOEXEC
        duplicate = ::fcntl(original, F_DUPFD_CLOEXEC, 0);
#else
        duplicate = ::dup(original);
        if (duplicate >= 0 && ::fcntl(duplicate, F_SETFD, FD_CLOEXEC) != 0) {
          (void)::close(duplicate);
          duplicate = -1;
        }
#endif
        if (duplicate < 0) {
          refusal = "descriptor_duplicate_failed";
        } else {
          if (native_lease) {
            // An uncounted pin: it keeps the lease (and its retained descriptors)
            // alive for this device, but is not a legacy borrower, so it neither
            // delays a source admission or drain nor is delayed by one.
            pin = std::shared_ptr<RouteOwnershipLease>(
                std::make_shared<RouteOwnershipLease::BorrowPin>(owner), owner.get());
          } else {
            pin = RouteOwnershipLease::PinBorrowLocked(owner);
          }
          if (!pin) {
            (void)::close(duplicate);
            duplicate = -1;
            refusal = "borrow_limit";
          }
        }
      }
    }
  }
  if (native_write_refused) {
    return MakeIoError("SB-STORAGE-DISK-SERVED-NATIVE-WRITE-REFUSED",
                       "storage.disk.served_native_write_refused", database_path);
  }
  if (refusal != nullptr) {
    return MakeIoError("SB-STORAGE-DISK-SERVED-REFUSED", "storage.disk.served_refused",
                       database_path + ":" + refusal);
  }
  // The path is the serialization key; it must name the owner's actual file.
  struct stat named{};
  struct stat held{};
  if (::stat(database_path.c_str(), &named) != 0 || ::fstat(duplicate, &held) != 0 ||
      named.st_dev != held.st_dev || named.st_ino != held.st_ino) {
    (void)::close(duplicate);
    return MakeIoError("SB-STORAGE-DISK-SERVED-PATH-MISMATCH",
                       "storage.disk.served_path_mismatch", database_path);
  }
  // A native read-only device takes no path guard: it shares no mutable state
  // (reads are positional on its own duplicate), and a reader must never wait
  // on another device (S3c).
  std::unique_lock<std::recursive_mutex> storage_guard;
  if (!native_lease) storage_guard = AcquireRouteOwnedStorageGuard(database_path);
  path_ = std::move(database_path);
  owner_lock_path_.clear();
  route_owner_lease_ = std::move(pin);
  route_owner_storage_guard_ = std::move(storage_guard);
  open_process_id_ = OwnershipProcessId();
  open_thread_id_ = std::this_thread::get_id();
  file_fd_ = duplicate;
  owner_lock_fd_ = -1;
  read_only_ = !writing;
  forced_ordered_writes_.store(writing && DescriptorHasForcedOrderedWrites(file_fd_),
                               std::memory_order_release);
  owner_lock_held_ = false;
  owner_lock_exclusive_ = false;
  native_data_file_owner_ = false;
  capabilities_.write_at = writing;
  capabilities_.extent_preallocation = writing;
  if (metric_device_class_.empty()) metric_device_class_ = "file";
  ServedDeviceOpens().fetch_add(1, std::memory_order_relaxed);
  IoResult result;
  result.status = DiskOkStatus();
  return result;
#endif
}

IoResult FileDevice::Close() {
  // Retire counted admission after the operation guard, not while close still
  // owns locks needed by a drained native transition. Sync failures retain it.
  std::shared_ptr<RouteOwnershipLease> retired_route_borrow;
  const auto operation_guard = AcquireOperationGuard();
  if (!is_open()) {
    return MakeIoError("SB-STORAGE-DISK-NOT-OPEN",
                       "storage.disk.not_open");
  }

  if (!read_only_) {
    std::string sync_detail;
#ifdef _WIN32
    if (!DurableSyncHandle(static_cast<HANDLE>(file_handle_), &sync_detail)) {
#else
    if (!DurableSyncFd(file_fd_, &sync_detail)) {
#endif
      return MakeIoError("SB-STORAGE-DISK-CLOSE-SYNC-FAILED",
                         "storage.disk.close_sync_failed",
                         sync_detail);
    }
  }
#ifdef _WIN32
  // SEARCH_KEY: SB_WINDOWS_OWNER_LOCK_FILE_RETAINED. Windows still keeps the
  // owner lock file on close; only POSIX removes it (SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE).
  // Owner direction 2026-10-30: the Windows team owns the Windows equivalent.
  std::string close_detail;
  if (!CloseDataFileHandle(file_handle_, &close_detail)) {
    return MakeIoError("SB-STORAGE-DISK-CLOSE-FAILED",
                       "storage.disk.close_failed",
                       close_detail);
  }
  file_handle_ = nullptr;
  if (owner_lock_handle_ != nullptr) {
    ::CloseHandle(static_cast<HANDLE>(owner_lock_handle_));
    owner_lock_handle_ = nullptr;
  }
#else
  std::string close_detail;
  if (!CloseDataFileHandle(file_fd_, &close_detail)) {
    return MakeIoError("SB-STORAGE-DISK-CLOSE-FAILED",
                       "storage.disk.close_failed",
                       close_detail);
  }
  file_fd_ = -1;
  if (owner_lock_fd_ >= 0) {
    // Release our handle, not another retained description's ownership.
    // SEARCH_KEY: SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE -- the acquiring
    // process removes the file while still holding the lock, then closes.
    if (open_process_id_ == OwnershipProcessId())
      ReleaseRemovableOwnerLockFile(owner_lock_fd_, owner_lock_path_);
    else
      (void)::close(owner_lock_fd_);
    owner_lock_fd_ = -1;
  }
#endif
  // Lock ownership is represented by the OS lock, not file existence. Orderly
  // close removes the file (owner direction 2026-10-30); a crash leaves it, and
  // the next owner reuses and then removes it.
  path_.clear();
  owner_lock_path_.clear();
  read_only_ = false;
  forced_ordered_writes_.store(false, std::memory_order_release);
  owner_lock_held_ = false;
  owner_lock_exclusive_ = false;
  native_data_file_owner_ = false;
  route_owner_storage_guard_ = std::unique_lock<std::recursive_mutex>{};
  retired_route_borrow = std::move(route_owner_lease_);
  open_process_id_ = 0;
  open_thread_id_ = {};
  capabilities_.write_at = true;
  capabilities_.extent_preallocation = false;

  IoResult result;
  result.status = DiskOkStatus();
  return result;
}

// SEARCH_KEY: SB_NATIVE_CREATE_EMPTY_FILE_UNLINK (owner Q108 = 1). See the
// header. The checks and the unlink run under the operation guard while our
// descriptor still holds the flock; Close follows in every case.
FileDevice::EmptyNativeCreateRemoval FileDevice::RemoveAndCloseIfStillEmptyNativeCreate() noexcept {
  return RemoveAndCloseNativeCreateImpl(0, false);
}

// SEARCH_KEY: SB_NATIVE_CREATE_PARTIAL_FILE_UNLINK (owner Q140 = 1). See the
// header. One body with the Q108 removal; only the emptiness test differs.
FileDevice::EmptyNativeCreateRemoval FileDevice::RemoveAndCloseNativeCreateWithBlankPageZero(
    u64 page_size_bytes) noexcept {
  if (page_size_bytes == 0) {
    try { if (is_open()) (void)Close(); } catch (...) {}
    return EmptyNativeCreateRemoval::not_owner;
  }
  return RemoveAndCloseNativeCreateImpl(page_size_bytes, true);
}

FileDevice::EmptyNativeCreateRemoval FileDevice::RemoveAndCloseNativeCreateImpl(
    u64 page_size_bytes, bool blank_page_zero_allowed) noexcept {
  using R = EmptyNativeCreateRemoval;
  R outcome = R::not_owner;
  try {
    {
      const auto operation_guard = AcquireOperationGuard();
      if (!is_open() || read_only_ || !native_data_file_owner_) {
        outcome = R::not_owner;
      } else {
#ifdef _WIN32
        (void)page_size_bytes;
        (void)blank_page_zero_allowed;
        outcome = R::not_owner;  // Native ownership is refused on Windows (S1).
#else
        struct stat ours {};
        struct stat named {};
        // Q140: for a non-empty file, read its page zero (or what exists of
        // it) through our own descriptor while we hold the flock.
        const auto page_zero_blank = [&]() -> std::optional<bool> {
          const u64 want = std::min<u64>(static_cast<u64>(ours.st_size), page_size_bytes);
          std::vector<unsigned char> bytes(static_cast<std::size_t>(want));
          std::size_t done = 0;
          while (done < bytes.size()) {
            const auto got = ::pread(file_fd_, bytes.data() + done, bytes.size() - done,
                                     static_cast<off_t>(done));
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) return std::nullopt;
            done += static_cast<std::size_t>(got);
          }
          return std::all_of(bytes.begin(), bytes.end(), [](unsigned char b) { return b == 0; });
        };
        if (::fstat(file_fd_, &ours) != 0) {
          outcome = R::inspect_failed;
        } else if (ours.st_size != 0 && !blank_page_zero_allowed) {
          outcome = R::not_empty;
        } else {
          const bool was_empty = ours.st_size == 0;
          std::optional<bool> blank = true;
          if (!was_empty) blank = page_zero_blank();
          if (!blank) {
            outcome = R::inspect_failed;
          } else if (!*blank) {
            outcome = R::page_zero_not_blank;
          } else if (::lstat(path_.c_str(), &named) != 0 ||
                     named.st_dev != ours.st_dev || named.st_ino != ours.st_ino) {
            outcome = R::path_replaced;
          } else if (::unlink(path_.c_str()) != 0) {
            outcome = R::unlink_failed;
          } else {
            outcome = was_empty ? R::removed : R::removed_page_zero_blank;
          }
        }
#endif
      }
    }
    if (is_open()) (void)Close();
  } catch (...) {
    if (outcome == R::removed || outcome == R::removed_page_zero_blank) return outcome;
    outcome = R::inspect_failed;
  }
  return outcome;
}

FileDevice::NativeWriterDeviceClose FileDevice::CloseNativeWriterWithoutSync() {
  NativeWriterDeviceClose out;
  std::shared_ptr<RouteOwnershipLease> retired;
  bool all_retired=false;
  {
    const auto guard=AcquireOperationGuard();
    const auto close=[&](auto& handle){NativeWriterHandleClose result;
#ifdef _WIN32
      if(handle==nullptr)return result;
      result.attempted=true;
      if(::CloseHandle(static_cast<HANDLE>(handle))){handle=nullptr;result.disposition=NativeWriterCloseDisposition::released;}
      else {result.native_error=::GetLastError();
        if(result.native_error==ERROR_INVALID_HANDLE){handle=nullptr;result.disposition=NativeWriterCloseDisposition::released_after_error;}
        else result.disposition=NativeWriterCloseDisposition::retained;}
#else
      if(handle<0)return result;
      result.attempted=true;
      const int original=handle;
      if(::close(original)==0){handle=-1;result.disposition=NativeWriterCloseDisposition::released;}
      else {result.native_error=errno;
#if defined(__linux__)
        // Linux releases its descriptor before reporting late errors. Even an
        // EINTR is not retryable; another thread may already have reused it.
        handle=-1;result.disposition=NativeWriterCloseDisposition::released_after_error;
#else
        // POSIX versions and platforms disagree about EINTR. Quarantine rather
        // than guess/retry a potentially reused descriptor; retain uncertainty.
        handle=-1;result.disposition=NativeWriterCloseDisposition::indeterminate_quarantined;
#endif
      }
#endif
      return result;};
#ifdef _WIN32
    out.data=close(file_handle_);
    if(file_handle_==nullptr)forced_ordered_writes_.store(false,std::memory_order_release);
    if(file_handle_==nullptr)out.ownership=close(owner_lock_handle_);
    else if(owner_lock_handle_!=nullptr)out.ownership.disposition=NativeWriterCloseDisposition::retained;
    all_retired=file_handle_==nullptr&&owner_lock_handle_==nullptr;
#else
    out.data=close(file_fd_);
    if(file_fd_<0)forced_ordered_writes_.store(false,std::memory_order_release);
    // SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE: unlink while still holding it.
    if(file_fd_<0&&open_process_id_==OwnershipProcessId())
      UnlinkOwnerLockPathIfHeld(owner_lock_fd_,owner_lock_path_);
    if(file_fd_<0)out.ownership=close(owner_lock_fd_);
    else if(owner_lock_fd_>=0)out.ownership.disposition=NativeWriterCloseDisposition::retained;
    all_retired=file_fd_<0&&owner_lock_fd_<0;
#endif
    if(all_retired){retired=std::move(route_owner_lease_);open_process_id_=0;open_thread_id_={};
      owner_lock_held_=owner_lock_exclusive_=native_data_file_owner_=false;capabilities_.write_at=false;capabilities_.extent_preallocation=false;}
  }
  // Erasing diagnostic strings and retiring route owners can invoke allocation
  // or callbacks: never do it while the device operation guard is held.
  if(all_retired){path_.clear();owner_lock_path_.clear();}
  return out;
}

IoResult FileDevice::ReadAt(u64 offset, void* buffer, usize bytes) {
  return ReadAtImpl(offset,buffer,bytes,nullptr);
}

FileDevice::ReadLatencyBatch::~ReadLatencyBatch() {
  for(usize i=0;i<count_;++i){const auto& sample=samples_[i];
    device_.PublishIoLatency(LatencyOperation::read,sample.micros,"ok",sample.context,sample.opened);
  }
}

IoResult FileDevice::ReadLatencyBatch::ReadAt(u64 offset,void* buffer,usize bytes) {
  return device_.ReadAtImpl(offset,buffer,bytes,this);
}

IoResult FileDevice::ReadAtImpl(u64 offset, void* buffer, usize bytes, ReadLatencyBatch* batch) {
  const auto operation_guard = AcquireOperationGuard();
  const auto metric_start = Clock::now();
  if (!is_open()) {
    return MakeIoError("SB-STORAGE-DISK-NOT-OPEN",
                       "storage.disk.not_open");
  }
  if (buffer == nullptr && bytes != 0) {
    return MakeIoError("SB-STORAGE-DISK-READ-BUFFER-NULL",
                       "storage.disk.read_buffer_null");
  }
  const auto checked_extent = CheckFileDeviceExtent(offset, bytes);
  if (!checked_extent.ok()) {
    return MakeIoError(checked_extent.diagnostic.diagnostic_code,
                       checked_extent.diagnostic.message_key,
                       std::to_string(offset) + ":" + std::to_string(bytes));
  }
  if (bytes == 0) {
    IoResult result;
    result.status = DiskOkStatus();
    return result;
  }

  usize transferred = 0;
  std::string read_detail;
#ifdef _WIN32
  const bool read_ok = NativeReadAt(file_handle_,
                                    offset,
                                    buffer,
                                    bytes,
                                    &transferred,
                                    &read_detail);
#else
  const bool read_ok = NativeReadAt(file_fd_,
                                    offset,
                                    buffer,
                                    bytes,
                                    &transferred,
                                    &read_detail);
#endif
  if (!read_ok) {
    return MakeIoError("SB-STORAGE-DISK-READ-SHORT",
                       "storage.disk.read_short",
                       read_detail.empty() ? std::to_string(offset) : read_detail,
                       transferred);
  }

  IoResult result;
  result.status = DiskOkStatus();
  result.bytes_transferred = transferred;
  if(!batch)ObserveIoLatency(LatencyOperation::read,ElapsedMicros(metric_start),"ok");
  else if(batch->count_<batch->samples_.size())
    batch->samples_[batch->count_++]={metric_context_,ElapsedMicros(metric_start),!path_.empty()};
  else {
    auto value=rejected_io_latency_.load(std::memory_order_relaxed);
    while(value!=std::numeric_limits<u64>::max()&&!rejected_io_latency_.compare_exchange_weak(
      value,value+1,std::memory_order_relaxed)){}
  }
  return result;
}

FileDevice::WriteLatencyBatch::~WriteLatencyBatch(){
  for(usize i=0;i<count_;++i){const auto& sample=samples_[i];
    device_.PublishIoLatency(sample.sync?LatencyOperation::sync:LatencyOperation::write,
      sample.micros,sample.result,sample.context,sample.opened);
  }
}
IoResult FileDevice::WriteLatencyBatch::WriteAt(u64 offset,const void* buffer,usize bytes){
  return device_.WriteAtImpl(offset,buffer,bytes,this);
}
IoResult FileDevice::WriteLatencyBatch::Sync(){return device_.SyncImpl(this);}
void FileDevice::CaptureWriteLatency(WriteLatencyBatch* batch,bool sync,double micros,const char* result) noexcept {
  if(!batch)ObserveIoLatency(sync?LatencyOperation::sync:LatencyOperation::write,micros,result);
  else if(batch->count_<batch->samples_.size())
    batch->samples_[batch->count_++]={metric_context_,micros,result,sync,!path_.empty()};
  else {
    auto value=rejected_io_latency_.load(std::memory_order_relaxed);
    while(value!=std::numeric_limits<u64>::max()&&!rejected_io_latency_.compare_exchange_weak(
      value,value+1,std::memory_order_relaxed)){}
  }
}
IoResult FileDevice::WriteAt(u64 offset,const void* buffer,usize bytes){return WriteAtImpl(offset,buffer,bytes,nullptr);}
IoResult FileDevice::WriteAtImpl(u64 offset, const void* buffer, usize bytes,WriteLatencyBatch* batch) {
  const auto operation_guard = AcquireOperationGuard();
  const auto metric_start = Clock::now();
  if (!is_open()) {
    return MakeIoError("SB-STORAGE-DISK-NOT-OPEN",
                       "storage.disk.not_open");
  }
  if (buffer == nullptr && bytes != 0) {
    return MakeIoError("SB-STORAGE-DISK-WRITE-BUFFER-NULL",
                       "storage.disk.write_buffer_null");
  }
  if (read_only_) {
    RecordDiskPolicyViolation("read_only_write_rejected",
                              DiskDevicePolicy{},
                              path_);
    return MakeIoError("SB-STORAGE-DISK-WRITE-READ-ONLY",
                       "storage.disk.write_read_only",
                       std::to_string(offset));
  }
  const auto checked_extent = CheckFileDeviceExtent(offset, bytes);
  if (!checked_extent.ok()) {
    return MakeIoError(checked_extent.diagnostic.diagnostic_code,
                       checked_extent.diagnostic.message_key,
                       std::to_string(offset) + ":" + std::to_string(bytes));
  }
  if (bytes == 0) {
    IoResult result;
    result.status = DiskOkStatus();
    return result;
  }
  if (TestWriteFaultArmedFor(path_)) {
    return MakeIoError("SB-STORAGE-DISK-WRITE-FAILED", "storage.disk.write_failed",
                       "test_device_write_fault:" + std::to_string(offset), 0);
  }

  usize transferred = 0;
  std::string write_detail;
#ifdef _WIN32
  const bool write_ok = NativeWriteAt(file_handle_,
                                      offset,
                                      buffer,
                                      bytes,
                                      &transferred,
                                      &write_detail);
#else
  const bool write_ok = NativeWriteAt(file_fd_,
                                      offset,
                                      buffer,
                                      bytes,
                                      &transferred,
                                      &write_detail);
#endif
  if (!write_ok || transferred != bytes) {
    return MakeIoError("SB-STORAGE-DISK-WRITE-FAILED",
                       "storage.disk.write_failed",
                       write_detail.empty() ? std::to_string(offset) : write_detail,
                       transferred);
  }

  IoResult result;
  result.status = DiskOkStatus();
  result.bytes_transferred = bytes;
  CaptureWriteLatency(batch,false,ElapsedMicros(metric_start),"ok");
  return result;
}

PreallocateExtentResult FileDevice::PreallocateExtent(u64 offset, u64 bytes) {
  const auto operation_guard = AcquireOperationGuard();
  PreallocateExtentResult result;
  result.status = DiskOkStatus();
  result.offset = offset;
  result.bytes = bytes;

  if (!is_open()) {
    result.status = DiskErrorStatus();
    result.diagnostic = MakeDiskDiagnostic(result.status,
                                           "SB-STORAGE-DISK-NOT-OPEN",
                                           "storage.disk.not_open",
                                           path_);
    return result;
  }
  if (read_only_) {
    RecordDiskPolicyViolation("read_only_preallocation_rejected",
                              DiskDevicePolicy{},
                              path_);
    result.status = DiskErrorStatus();
    result.diagnostic = MakeDiskDiagnostic(result.status,
                                           "SB-STORAGE-DISK-PREALLOCATE-READ-ONLY",
                                           "storage.disk.preallocate_read_only",
                                           path_,
                                           std::to_string(offset));
    return result;
  }
  if (AddWouldOverflow(offset, bytes)) {
    result.status = DiskErrorStatus();
    result.diagnostic = MakeDiskDiagnostic(result.status,
                                           "SB-STORAGE-DISK-PREALLOCATE-RANGE-OVERFLOW",
                                           "storage.disk.preallocate_range_overflow",
                                           path_,
                                           std::to_string(offset) + ":" +
                                               std::to_string(bytes));
    return result;
  }
  // Do not narrow the public u64 count before validating the native count type.
  if (bytes > std::numeric_limits<usize>::max()) {
    result.status = DiskErrorStatus();
    result.diagnostic = MakeDiskDiagnostic(result.status,
                                           "SB-STORAGE-DISK-BYTE-COUNT-CONVERSION-OVERFLOW",
                                           "storage.disk.byte_count_conversion_overflow",
                                           path_, std::to_string(bytes));
    return result;
  }
  const auto checked_extent = CheckFileDeviceExtent(offset, static_cast<usize>(bytes));
  if (!checked_extent.ok()) {
    result.status = checked_extent.status;
    result.diagnostic = MakeDiskDiagnostic(result.status,
                                           checked_extent.diagnostic.diagnostic_code,
                                           checked_extent.diagnostic.message_key,
                                           path_,
                                           std::to_string(offset) + ":" + std::to_string(bytes));
    return result;
  }

  if (bytes == 0) {
    result.strategy = "noop";
    return result;
  }
  const auto size_before = Size();
  if (!size_before.ok()) {
    result.status = size_before.status;
    result.diagnostic = size_before.diagnostic;
    return result;
  }

  result.platform_preallocation_attempted = true;
  bool unsupported = false;
  std::string strategy;
  std::string preallocate_detail;
#ifdef _WIN32
  const bool platform_ok = NativePreallocateExtent(file_handle_,
                                                   offset,
                                                   bytes,
                                                   &strategy,
                                                   &unsupported,
                                                   &preallocate_detail);
#else
  const bool platform_ok = NativePreallocateExtent(file_fd_,
                                                   offset,
                                                   bytes,
                                                   &strategy,
                                                   &unsupported,
                                                   &preallocate_detail,
                                                   &result.native_error);
#endif
  result.strategy = strategy.empty() ? "platform_extent_preallocation" : strategy;
  // Preserve known effects on all subsequent failures; an error is not rollback.
  result.platform_preallocation_succeeded = platform_ok;
  if (!platform_ok && !unsupported) {
    result.status = DiskErrorStatus();
    result.strategy = strategy.empty() ? "platform_extent_preallocation" : strategy;
    result.diagnostic = MakeDiskDiagnostic(result.status,
                                           "SB-STORAGE-DISK-PREALLOCATE-FAILED",
                                           "storage.disk.preallocate_failed",
                                           path_,
                                           preallocate_detail.empty()
                                               ? std::to_string(offset) + ":" +
                                                     std::to_string(bytes)
                                               : preallocate_detail);
    return result;
  }

  if (!platform_ok) {
    result.fallback_reason = preallocate_detail.empty()
                                 ? "platform extent preallocation unsupported"
                                 : preallocate_detail;
    result.strategy = "existing_logical_extent";
  }
  const auto size_after = Size();
  if (!size_after.ok()) {
    result.status = size_after.status;
    result.diagnostic = size_after.diagnostic;
    return result;
  }
  result.logical_size_extended = size_after.size_bytes > size_before.size_bytes;
  const u64 expected_end = offset + bytes;
  if (size_after.size_bytes < expected_end) {
    // Only extend beyond EOF. Never zero a caller's existing byte on fallback
    // or retry. WriteAt participates in the same retained-device guard.
    if (!platform_ok) result.strategy = "last_byte_extend";
    const unsigned char zero = 0;
    const auto extend = WriteAt(expected_end - 1, &zero, sizeof(zero));
    if (!extend.ok()) {
      result.status = extend.status;
      result.diagnostic = extend.diagnostic;
      return result;
    }
    result.fallback_extension_used = !platform_ok;
    result.logical_size_extended = expected_end > size_before.size_bytes;
  }
  result.logical_extent_available = true;
  return result;
}

IoResult FileDevice::Sync(){return SyncImpl(nullptr);}
IoResult FileDevice::SyncImpl(WriteLatencyBatch* batch) {
  const auto operation_guard = AcquireOperationGuard();
  const auto metric_start = Clock::now();
  if (!is_open()) {
    return MakeIoError("SB-STORAGE-DISK-NOT-OPEN",
                       "storage.disk.not_open");
  }

  if (read_only_) {
    IoResult result;
    result.status = DiskOkStatus();
    CaptureWriteLatency(batch,true,ElapsedMicros(metric_start),"read_only_noop");
    return result;
  }
  if (TestWriteFaultArmedFor(path_)) {
    return MakeIoError("SB-STORAGE-DISK-SYNC-FAILED", "storage.disk.sync_failed",
                       "test_device_write_fault");
  }

  std::string sync_detail;
#ifdef _WIN32
  if (!DurableSyncHandle(static_cast<HANDLE>(file_handle_), &sync_detail)) {
#else
  if (!DurableSyncFd(file_fd_, &sync_detail)) {
#endif
    return MakeIoError("SB-STORAGE-DISK-SYNC-FAILED",
                       "storage.disk.sync_failed",
                       sync_detail);
  }

  IoResult result;
  result.status = DiskOkStatus();
  CaptureWriteLatency(batch,true,ElapsedMicros(metric_start),"ok");
  return result;
}

void FileDevice::SetMetricContext(scratchbird::core::platform::Uuid database_uuid,
                                  scratchbird::core::platform::Uuid filespace_uuid,
                                  scratchbird::core::platform::Uuid node_uuid,
                                  std::string filespace_role,
                                  std::string device_class) {
  // Allocate immutable labels before the device fence. Each buffered sample
  // retains this exact binary context across close/reopen or later replacement.
  auto context=std::make_shared<const MetricContext>(MetricContext{
    database_uuid,filespace_uuid,node_uuid,std::move(filespace_role),
    device_class.empty()?std::string("file"):std::move(device_class)});
  const auto operation_guard = AcquireOperationGuard();
  metric_context_=std::move(context);
}

ShrinkToResult FileDevice::ShrinkTo(u64 size_bytes) noexcept {
  ShrinkToResult out;
  try {
    const auto operation_guard = AcquireOperationGuard();
    if (!is_open()) {
      out.not_open = true;
      return out;
    }
    if (read_only_) {
      out.read_only = true;
      return out;
    }
#ifdef _WIN32
    out.unsupported_platform = true;
    return out;
#else
    const auto before = Size();
    if (!before.ok()) {
      out.size_unobservable = true;
      return out;
    }
    out.size_before = out.size_after = before.size_bytes;
    if (size_bytes > before.size_bytes) {
      out.would_grow = true;
      return out;
    }
    if (size_bytes == before.size_bytes) {
      out.ok = true;
      return out;
    }
    if (size_bytes > static_cast<u64>(std::numeric_limits<off_t>::max())) {
      out.native_error = EFBIG;
      return out;
    }
    if (::ftruncate(file_fd_, static_cast<off_t>(size_bytes)) != 0) {
      out.native_error = errno;
      if (const auto after = Size(); after.ok()) out.size_after = after.size_bytes;
      return out;
    }
    out.size_after = size_bytes;
    out.ok = true;
    return out;
#endif
  } catch (...) {
    out.ok = false;
    return out;
  }
}

IoResult FileDevice::OpenManagementDuplicate(const FileDevice& owner) {
  const auto operation_guard = AcquireOperationGuard();
  if (is_open()) return MakeIoError("SB-STORAGE-DISK-ALREADY-OPEN", "storage.disk.already_open", path_);
#ifdef _WIN32
  return MakeIoError("SB-STORAGE-DISK-MANAGEMENT-UNSUPPORTED-PLATFORM", "storage.disk.management_unsupported_platform", owner.path());
#else
  if (&owner == this) return MakeIoError("SB-STORAGE-DISK-MANAGEMENT-OWNER-REQUIRED", "storage.disk.management_owner_required");
  const auto owner_guard = owner.AcquireOperationGuard();
  if (!owner.is_open()) return MakeIoError("SB-STORAGE-DISK-MANAGEMENT-OWNER-REQUIRED", "storage.disk.management_owner_required");
  // Any OPEN WRITABLE device is a valid owner: a path-opened native owner (flock on its own description) and the hosted primary device (a dup
  // of the route lease's descriptor, which is NOT flagged native_data_file_owner) both share the one data-file flock through the duplicate.
  if (owner.read_only_)
    return MakeIoError("SB-STORAGE-DISK-MANAGEMENT-OWNER-REFUSED", "storage.disk.management_owner_refused", owner.path_);
#ifdef F_DUPFD_CLOEXEC
  const int duplicate = ::fcntl(owner.file_fd_, F_DUPFD_CLOEXEC, 0);
#else
  const int duplicate = ::dup(owner.file_fd_);
  if (duplicate >= 0 && ::fcntl(duplicate, F_SETFD, FD_CLOEXEC) != 0) {
    (void)::close(duplicate);
    return MakeIoError("SB-STORAGE-DISK-MANAGEMENT-DUPLICATE-FAILED", "storage.disk.management_duplicate_failed", owner.path_);
  }
#endif
  if (duplicate < 0) return MakeIoError("SB-STORAGE-DISK-MANAGEMENT-DUPLICATE-FAILED", "storage.disk.management_duplicate_failed", owner.path_);
  path_ = owner.path_;
  owner_lock_path_.clear();
  route_owner_lease_.reset();
  open_process_id_ = OwnershipProcessId();
  open_thread_id_ = std::this_thread::get_id();
  file_fd_ = duplicate;
  owner_lock_fd_ = -1;
  read_only_ = false;
  forced_ordered_writes_.store(DescriptorHasForcedOrderedWrites(file_fd_), std::memory_order_release);
  owner_lock_held_ = false;
  owner_lock_exclusive_ = false;
  native_data_file_owner_ = false;  // the flock stays the owner's: this device is not a second owner
  capabilities_.write_at = true;
  capabilities_.extent_preallocation = true;
  if (metric_device_class_.empty()) metric_device_class_ = "file";
  IoResult result;
  result.status = DiskOkStatus();
  return result;
#endif
}

IoResult FileDevice::OpenManagementDuplicateFromLease(const std::shared_ptr<RouteOwnershipLease>& owner, std::string database_path) {
  const auto operation_guard = AcquireOperationGuard();
  if (is_open()) return MakeIoError("SB-STORAGE-DISK-ALREADY-OPEN", "storage.disk.already_open", path_);
  if (!owner || database_path.empty())
    return MakeIoError("SB-STORAGE-DISK-SERVED-OWNER-REQUIRED", "storage.disk.served_owner_required", database_path);
#ifdef _WIN32
  return MakeIoError("SB-STORAGE-DISK-MANAGEMENT-UNSUPPORTED-PLATFORM", "storage.disk.management_unsupported_platform", database_path);
#else
  auto& registry = LeaseRegistry();
  if (owner->owner_pid_ != OwnershipProcessId() || registry.process_id != OwnershipProcessId())
    return MakeIoError("SB-STORAGE-DISK-SERVED-WRONG-PROCESS", "storage.disk.served_wrong_process", database_path);
  std::shared_ptr<RouteOwnershipLease> pin;
  int duplicate = -1;
  const char* refusal = nullptr;
  {
    std::lock_guard<std::mutex> guard(registry.mutex);
    if (!owner->native_data_file()) {
      refusal = "native_lease_required";
    } else if (!owner->issuing_ || !owner->valid()) {
      refusal = "withdrawn";
    } else if (owner->storage_access_ != RouteStorageAccess::read_write) {
      refusal = "writable_not_requested";
    } else if (owner->write_data_fd_ < 0) {
      refusal = "primary_not_bound";
    } else {
#ifdef F_DUPFD_CLOEXEC
      duplicate = ::fcntl(owner->write_data_fd_, F_DUPFD_CLOEXEC, 0);
#else
      duplicate = ::dup(owner->write_data_fd_);
      if (duplicate >= 0 && ::fcntl(duplicate, F_SETFD, FD_CLOEXEC) != 0) {
        (void)::close(duplicate);
        duplicate = -1;
      }
#endif
      if (duplicate < 0) refusal = "descriptor_duplicate_failed";
      else pin = std::shared_ptr<RouteOwnershipLease>(std::make_shared<RouteOwnershipLease::BorrowPin>(owner), owner.get());  // uncounted, as a native pin
    }
  }
  if (refusal != nullptr) return MakeIoError("SB-STORAGE-DISK-SERVED-REFUSED", "storage.disk.served_refused", database_path + ":" + refusal);
  struct stat named{};
  struct stat held{};
  if (::stat(database_path.c_str(), &named) != 0 || ::fstat(duplicate, &held) != 0 || named.st_dev != held.st_dev || named.st_ino != held.st_ino) {
    (void)::close(duplicate);
    return MakeIoError("SB-STORAGE-DISK-SERVED-PATH-MISMATCH", "storage.disk.served_path_mismatch", database_path);
  }
  path_ = std::move(database_path);
  owner_lock_path_.clear();
  route_owner_lease_ = std::move(pin);
  open_process_id_ = OwnershipProcessId();
  open_thread_id_ = std::this_thread::get_id();
  file_fd_ = duplicate;
  owner_lock_fd_ = -1;
  read_only_ = false;
  forced_ordered_writes_.store(DescriptorHasForcedOrderedWrites(file_fd_), std::memory_order_release);
  owner_lock_held_ = false;
  owner_lock_exclusive_ = false;
  native_data_file_owner_ = false;  // the flock stays the owner's: this device is not a second owner
  capabilities_.write_at = true;
  capabilities_.extent_preallocation = true;
  if (metric_device_class_.empty()) metric_device_class_ = "file";
  IoResult result;
  result.status = DiskOkStatus();
  return result;
#endif
}

SizeResult FileDevice::Size() const {
  const auto operation_guard = AcquireOperationGuard();
  SizeResult result;
  result.status = DiskOkStatus();

  if (path_.empty()) {
    result.status = DiskErrorStatus();
    result.diagnostic = MakeDiskDiagnostic(result.status,
                                           "SB-STORAGE-DISK-SIZE-NOT-OPEN",
                                           "storage.disk.size_not_open",
                                           path_);
    return result;
  }

  u64 size = 0;
  std::string size_detail;
#ifdef _WIN32
  const bool size_ok = NativeFileSize(file_handle_, &size, &size_detail);
#else
  const bool size_ok = NativeFileSize(file_fd_, &size, &size_detail);
#endif
  if (!size_ok) {
    result.status = DiskErrorStatus();
    result.diagnostic = MakeDiskDiagnostic(result.status,
                                           "SB-STORAGE-DISK-SIZE-FAILED",
                                           "storage.disk.size_failed",
                                           path_,
                                           size_detail);
    return result;
  }

  result.size_bytes = size;
  return result;
}

CapabilityResult FileDevice::Capabilities() const {
  const auto operation_guard = AcquireOperationGuard();
  CapabilityResult result;
  result.status = DiskOkStatus();
  result.capabilities = capabilities_;
  return result;
}

bool FileDevice::is_open() const {
  const auto operation_guard = AcquireOperationGuard();
#ifdef _WIN32
  return file_handle_ != nullptr;
#else
  return file_fd_ >= 0;
#endif
}

bool FileDevice::read_only() const {
  const auto operation_guard = AcquireOperationGuard();
  return read_only_;
}

const std::string& FileDevice::path() const {
  return path_;
}

IoResult FileDevice::MakeIoError(std::string diagnostic_code,
                                 std::string message_key,
                                 std::string detail,
                                 usize bytes_transferred) const {
  RecordDiskError(diagnostic_code.c_str(), path_);
  if (metric_context_ && !metric_context_->filespace.is_nil()) {
    (void)scratchbird::core::metrics::RecordFilespaceDeviceError(
        diagnostic_code,
        metric_context_->database,
        metric_context_->filespace,
        metric_context_->node,
        metric_context_->role,
        metric_context_->device_class);
  }
  IoResult result;
  result.status = DiskErrorStatus();
  result.bytes_transferred = bytes_transferred;
  result.diagnostic = MakeDiskDiagnostic(result.status,
                                         std::move(diagnostic_code),
                                         std::move(message_key),
                                         path_,
                                         std::move(detail));
  return result;
}

const char* DiskAccessModeName(DiskAccessMode mode) {
  switch (mode) {
    case DiskAccessMode::read_write: return "read_write";
    case DiskAccessMode::read_only: return "read_only";
  }
  return "unknown";
}

const char* DiskFsyncPolicyName(DiskFsyncPolicy policy) {
  switch (policy) {
    case DiskFsyncPolicy::never: return "never";
    case DiskFsyncPolicy::after_mutation: return "after_mutation";
    case DiskFsyncPolicy::always: return "always";
  }
  return "unknown";
}

const char* DiskChecksumPolicyName(DiskChecksumPolicy policy) {
  switch (policy) {
    case DiskChecksumPolicy::accept_declared: return "accept_declared";
    case DiskChecksumPolicy::require_supported: return "require_supported";
    case DiskChecksumPolicy::require_valid: return "require_valid";
  }
  return "unknown";
}

const char* UnknownPagePolicyName(UnknownPagePolicy policy) {
  switch (policy) {
    case UnknownPagePolicy::reject_all: return "reject_all";
    case UnknownPagePolicy::allow_unknown_safe_read_only: return "allow_unknown_safe_read_only";
    case UnknownPagePolicy::reject_cluster_pages_until_mapping_available:
      return "reject_cluster_pages_until_mapping_available";
    case UnknownPagePolicy::allow_encrypted_opaque_read_only: return "allow_encrypted_opaque_read_only";
  }
  return "unknown";
}

CheckedFileExtentResult CheckFileDeviceExtent(u64 offset, usize bytes) {
  BoundedIoResult receipt;
  receipt.error = BoundedExtentError(offset, bytes);
  if (!receipt.ok()) {
    const auto message = BoundedIoMessage(receipt);
    const auto detail = receipt.error == BoundedIoError::offset_overflow ? std::to_string(offset)
      : receipt.error == BoundedIoError::count_overflow ? std::to_string(bytes)
      : std::to_string(offset) + ":" + std::to_string(bytes);
    return DiskCheckedExtentError(message.code, message.key, detail);
  }

  CheckedFileExtentResult result;
  result.status = DiskOkStatus();
  result.offset = offset;
  result.bytes = bytes;
  return result;
}

CheckedFileExtentResult CheckDevicePageOffset(u32 page_size,
                                              u64 page_number,
                                              u64 in_page_offset) {
  if (!IsSupportedDatabasePageSize(page_size)) {
    return DiskCheckedExtentError("SB-STORAGE-DISK-PAGE-SIZE-INVALID",
                                  "storage.disk.page_size_invalid",
                                  std::to_string(page_size));
  }
  if (in_page_offset >= page_size) {
    return DiskCheckedExtentError("SB-STORAGE-DISK-PAGE-IN-PAGE-OFFSET-INVALID",
                                  "storage.disk.page_in_page_offset_invalid",
                                  std::to_string(in_page_offset));
  }
  const u64 page_size_u64 = static_cast<u64>(page_size);
  if (MulWouldOverflow(page_size_u64, page_number)) {
    return DiskCheckedExtentError("SB-STORAGE-DISK-PAGE-OFFSET-OVERFLOW",
                                  "storage.disk.page_offset_overflow",
                                  std::to_string(page_size) + ":" + std::to_string(page_number));
  }
  const u64 base_offset = page_size_u64 * page_number;
  if (AddWouldOverflow(base_offset, in_page_offset)) {
    return DiskCheckedExtentError("SB-STORAGE-DISK-PAGE-OFFSET-OVERFLOW",
                                  "storage.disk.page_offset_overflow",
                                  std::to_string(page_size) + ":" + std::to_string(page_number) +
                                      ":" + std::to_string(in_page_offset));
  }
  return CheckFileDeviceExtent(base_offset + in_page_offset, 0);
}

DiskHealthResult CheckDiskDeviceHealth(const FileDevice& device,
                                       const DiskDevicePolicy& policy) {
  DiskHealthSnapshot snapshot;
  snapshot.opened = device.is_open();
  snapshot.read_only = device.read_only();
  snapshot.page_size = policy.page_size;
  snapshot.file_present = !device.path().empty() && std::filesystem::exists(device.path());

  if (policy.require_open_device && !snapshot.opened) {
    return DiskHealthError("SB-STORAGE-DISK-HEALTH-NOT-OPEN",
                           "storage.disk.health_not_open",
                           device,
                           policy,
                           snapshot);
  }
  if (!snapshot.file_present) {
    return DiskHealthError("SB-STORAGE-DISK-HEALTH-FILE-MISSING",
                           "storage.disk.health_file_missing",
                           device,
                           policy,
                           snapshot);
  }

  const auto capabilities = device.Capabilities();
  if (!capabilities.ok()) {
    return DiskHealthError("SB-STORAGE-DISK-HEALTH-CAPABILITY-FAILED",
                           "storage.disk.health_capability_failed",
                           device,
                           policy,
                           snapshot,
                           capabilities.diagnostic.diagnostic_code);
  }
  snapshot.can_read = capabilities.capabilities.read_at;
  snapshot.can_write = capabilities.capabilities.write_at;
  snapshot.can_sync = capabilities.capabilities.sync;

  const auto size = device.Size();
  snapshot.size_query_ok = size.ok();
  if (!size.ok()) {
    return DiskHealthError("SB-STORAGE-DISK-HEALTH-SIZE-FAILED",
                           "storage.disk.health_size_failed",
                           device,
                           policy,
                           snapshot,
                           size.diagnostic.diagnostic_code);
  }
  snapshot.size_bytes = size.size_bytes;
  snapshot.size_aligned = policy.page_size == 0 || (snapshot.size_bytes % policy.page_size) == 0;
  if (policy.require_size_alignment && !snapshot.size_aligned) {
    RecordDiskPolicyViolation("size_alignment_failed", policy, device.path());
    return DiskHealthError("SB-STORAGE-DISK-HEALTH-SIZE-UNALIGNED",
                           "storage.disk.health_size_unaligned",
                           device,
                           policy,
                           snapshot,
                           std::to_string(snapshot.size_bytes));
  }
  if (!snapshot.can_read) {
    RecordDiskPolicyViolation("read_not_supported", policy, device.path());
    return DiskHealthError("SB-STORAGE-DISK-HEALTH-READ-UNAVAILABLE",
                           "storage.disk.health_read_unavailable",
                           device,
                           policy,
                           snapshot);
  }
  if (policy.access_mode == DiskAccessMode::read_write && !snapshot.can_write) {
    RecordDiskPolicyViolation("write_not_supported", policy, device.path());
    return DiskHealthError("SB-STORAGE-DISK-HEALTH-WRITE-UNAVAILABLE",
                           "storage.disk.health_write_unavailable",
                           device,
                           policy,
                           snapshot);
  }
  if (policy.fsync_policy != DiskFsyncPolicy::never && !snapshot.can_sync) {
    RecordDiskPolicyViolation("sync_not_supported", policy, device.path());
    return DiskHealthError("SB-STORAGE-DISK-HEALTH-SYNC-UNAVAILABLE",
                           "storage.disk.health_sync_unavailable",
                           device,
                           policy,
                           snapshot);
  }

  RecordDiskHealth("ok", policy, device.path());
  DiskHealthResult result;
  result.status = DiskOkStatus();
  snapshot.health = "ok";
  result.snapshot = std::move(snapshot);
  return result;
}

IoResult SyncFileDeviceWithPolicy(FileDevice* device,
                                  const DiskDevicePolicy& policy) {
  if (device == nullptr) {
    RecordDiskPolicyViolation("sync_null_device", policy, {});
    return DiskPolicyIoError("SB-STORAGE-DISK-SYNC-DEVICE-NULL",
                             "storage.disk.sync_device_null",
                             {});
  }
  if (policy.fsync_policy == DiskFsyncPolicy::never) {
    IoResult result;
    result.status = DiskOkStatus();
    return result;
  }
  return device->Sync();
}

IoResult SyncFilesystemPath(const std::string& path, bool writable) {
  std::string detail;
  if (DurableSyncPath(path, writable, &detail)) {
    IoResult result;
    result.status = DiskOkStatus();
    return result;
  }
  return DiskPolicyIoError("SB-STORAGE-DISK-PATH-SYNC-FAILED",
                           "storage.disk.path_sync_failed",
                           path,
                           detail);
}

IoResult SyncParentDirectoryPath(const std::string& path) {
  std::string detail;
  if (DurableSyncParentDirectory(path, &detail)) {
    IoResult result;
    result.status = DiskOkStatus();
    return result;
  }
  return DiskPolicyIoError("SB-STORAGE-DISK-PARENT-SYNC-FAILED",
                           "storage.disk.parent_sync_failed",
                           path,
                           detail);
}

#ifndef _WIN32
// SEARCH_KEY: SB_OWNER_LOCK_FILE_REMOVED_ON_CLOSE
OwnerLockFileAcquireResult AcquireRemovableOwnerLockFile(const std::string& path,
                                                         int extra_open_flags) {
  OwnerLockFileAcquireResult result;
  // Each retry means a previous owner removed the file between our open and
  // our lock. That cannot repeat indefinitely without a live owner churning
  // the path, so the bound only stops a pathological loop.
  for (int attempt = 0; attempt < 64; ++attempt) {
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | extra_open_flags, 0600);
    if (fd < 0) {
      result.error = errno;
      return result;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
      const int error = errno;
      (void)::close(fd);
      result.held_by_other = error == EWOULDBLOCK || error == EAGAIN;
      result.error = error;
      return result;
    }
    struct stat held{};
    struct stat named{};
    if (::fstat(fd, &held) != 0) {
      result.error = errno;
      (void)::close(fd);
      return result;
    }
    if (::stat(path.c_str(), &named) == 0 && named.st_dev == held.st_dev &&
        named.st_ino == held.st_ino) {
      result.fd = fd;
      return result;
    }
    // The inode we locked was unlinked by its previous owner: it no longer
    // excludes anyone. Drop it and lock whatever the path names now.
    (void)::close(fd);
  }
  result.error = EAGAIN;
  return result;
}

namespace {
// Unlink only while `fd` still holds the inode the path names.
void UnlinkOwnerLockPathIfHeld(int fd, const std::string& path) noexcept {
  if (fd < 0 || path.empty()) return;
  struct stat held{};
  struct stat named{};
  if (::fstat(fd, &held) == 0 && ::stat(path.c_str(), &named) == 0 &&
      named.st_dev == held.st_dev && named.st_ino == held.st_ino) {
    (void)::unlink(path.c_str());
  }
}
}  // namespace

void ReleaseRemovableOwnerLockFile(int fd, const std::string& path) noexcept {
  if (fd < 0) return;
  UnlinkOwnerLockPathIfHeld(fd, path);
  (void)::close(fd);
}
#endif

DiskPageHeaderResult ReadDevicePageHeader(FileDevice* device,
                                          u32 page_size,
                                          u64 page_number,
                                          const DiskDevicePolicy& policy) {
  if (device == nullptr) {
    PageClassification classification;
    classification.kind = PageClassificationKind::invalid_header;
    return DiskPageHeaderError("SB-STORAGE-DISK-PAGE-DEVICE-NULL",
                               "storage.disk.page_device_null",
                               device,
                               policy,
                               classification);
  }
  if (page_size < kPageHeaderSerializedBytes) {
    PageClassification classification;
    classification.kind = PageClassificationKind::invalid_header;
    return DiskPageHeaderError("SB-STORAGE-DISK-PAGE-SIZE-TOO-SMALL",
                               "storage.disk.page_size_too_small",
                               device,
                               policy,
                               classification,
                               std::to_string(page_size));
  }

  SerializedPageHeader serialized{};
  const auto checked_offset = CheckDevicePageOffset(page_size, page_number);
  if (!checked_offset.ok()) {
    DiskPageHeaderResult result;
    result.status = checked_offset.status;
    result.diagnostic = checked_offset.diagnostic;
    return result;
  }
  const auto checked_extent = CheckFileDeviceExtent(checked_offset.offset, serialized.size());
  if (!checked_extent.ok()) {
    DiskPageHeaderResult result;
    result.status = checked_extent.status;
    result.diagnostic = checked_extent.diagnostic;
    return result;
  }
  const auto read = device->ReadAt(checked_offset.offset,
                                  serialized.data(),
                                  serialized.size());
  if (!read.ok()) {
    DiskPageHeaderResult result;
    result.status = read.status;
    result.diagnostic = read.diagnostic;
    return result;
  }

  PageClassification classification = ClassifyPageHeader(serialized);
  if (!PolicyAllowsClassification(classification.kind, policy)) {
    return DiskPageHeaderError("SB-STORAGE-DISK-PAGE-POLICY-REJECTED",
                               "storage.disk.page_policy_rejected",
                               device,
                               policy,
                               classification,
                               PageClassificationKindName(classification.kind));
  }
  if (policy.checksum_policy != DiskChecksumPolicy::accept_declared &&
      classification.kind == PageClassificationKind::checksum_mismatch) {
    return DiskPageHeaderError("SB-STORAGE-DISK-PAGE-CHECKSUM-REJECTED",
                               "storage.disk.page_checksum_rejected",
                               device,
                               policy,
                               classification);
  }

  DiskPageHeaderResult result;
  result.status = DiskOkStatus();
  result.serialized = serialized;
  result.classification = std::move(classification);
  return result;
}

DiagnosticRecord MakeDiskDiagnostic(Status status,
                                    std::string diagnostic_code,
                                    std::string message_key,
                                    std::string path,
                                    std::string detail) {
  std::vector<DiagnosticArgument> arguments;
  arguments.push_back({"path", path});
  if (!detail.empty()) {
    arguments.push_back({"detail", detail});
  }

  return MakeDiagnostic(status.code,
                        status.severity,
                        status.subsystem,
                        std::move(diagnostic_code),
                        std::move(message_key),
                        std::move(arguments),
                        {},
                        "storage.disk");
}

}  // namespace scratchbird::storage::disk
