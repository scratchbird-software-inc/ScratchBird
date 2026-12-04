// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

// SEARCH_KEY: SB_NATIVE_DATABASE_OPEN_DISCOVERY (owner 2026-11-16, legacy cut
// + thin-slice step S3a). "The moment you can create a valid database, the
// legacy support is dropped." The opening process (server, embedded client,
// C++ driver embedded mode, the engine ABI open, the lifecycle operations)
// assumes the file is native and has no allowance for any other format. It is
// handed a path and discovers everything from the file itself: the first block
// (the 4096-byte SBFP bootstrap, which states the page size), then the rest of
// page zero. Anything else is "not a valid database" and the open stops, with
// the bootstrap or page-zero refusal as the detail. A legacy (SBDBV001) file is
// therefore refused here, read-only, untouched, and no lock file is made: the
// device is opened with native data-file ownership (S1), whose only authority
// is a flock on the data descriptor.
//
// Decryption (owner Q253): an optional man-in-the-middle translator. With a
// key the opener would assume the file is encrypted and decrypt every block
// before processing it. Encryption is not implemented, so a supplied key is
// refused (DATABASE.OPEN_DECRYPTION_UNAVAILABLE) before anything is opened;
// no decryption is invented here.
//
// This is discovery only: it grants no serving, no MGA admission and no write.

#include "disk_device.hpp"
#include "filespace_bootstrap.hpp"
#include "filespace_page_zero.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace scratchbird::storage::database {

// The specific refusal codes of the legacy cut (owner Q193: specific codes).
// OLD (until 2026-12-01): every bootstrap and page-zero refusal returned ONE code, kOpenNotAValidDatabaseCode, and differed only in
// the detail string.  NEW (owner rule: one distinct code per cause; errors are message vectors the parser renders): each
// FilespaceBootstrapError and FilespacePageZeroError has its own code below; the detail string ("bootstrap:<error>",
// "page_zero:<error>") is unchanged.  kOpenNotAValidDatabaseCode is kept as the retired umbrella name (no refusal is produced
// with it any more); it is not deleted so a consumer that still names it fails to match rather than fails to compile.
inline constexpr std::string_view kOpenNotAValidDatabaseCode = "DATABASE.OPEN_NOT_A_VALID_DATABASE";
// Bootstrap (first 4096 bytes) causes.
inline constexpr std::string_view kOpenBootstrapFramingInvalidCode = "DATABASE.OPEN_BOOTSTRAP_FRAMING_INVALID";  // magic / version / length
inline constexpr std::string_view kOpenBootstrapReservedNonzeroCode = "DATABASE.OPEN_BOOTSTRAP_RESERVED_NONZERO";
inline constexpr std::string_view kOpenBootstrapDigestMismatchCode = "DATABASE.OPEN_BOOTSTRAP_DIGEST_MISMATCH";
inline constexpr std::string_view kOpenBootstrapHashProviderFailedCode = "DATABASE.OPEN_BOOTSTRAP_HASH_PROVIDER_FAILED";
inline constexpr std::string_view kOpenBootstrapIdentityInvalidCode = "DATABASE.OPEN_BOOTSTRAP_IDENTITY_INVALID";
inline constexpr std::string_view kOpenPageProfileUnsupportedCode = "DATABASE.OPEN_PAGE_PROFILE_UNSUPPORTED";
inline constexpr std::string_view kOpenFormatGenerationUnsupportedCode = "DATABASE.OPEN_FORMAT_GENERATION_UNSUPPORTED";
inline constexpr std::string_view kOpenBootstrapFlagsUnknownCode = "DATABASE.OPEN_BOOTSTRAP_FLAGS_UNKNOWN";
inline constexpr std::string_view kOpenChecksumProfileUnsupportedCode = "DATABASE.OPEN_CHECKSUM_PROFILE_UNSUPPORTED";
inline constexpr std::string_view kOpenBootstrapRoleInvalidCode = "DATABASE.OPEN_BOOTSTRAP_ROLE_INVALID";
inline constexpr std::string_view kOpenBootstrapStateInvalidCode = "DATABASE.OPEN_BOOTSTRAP_STATE_INVALID";
inline constexpr std::string_view kOpenEncryptionProfileInvalidCode = "DATABASE.OPEN_ENCRYPTION_PROFILE_INVALID";
inline constexpr std::string_view kOpenBootstrapBindingMismatchCode = "DATABASE.OPEN_BOOTSTRAP_BINDING_MISMATCH";
inline constexpr std::string_view kOpenBootstrapDeviceNotOpenCode = "DATABASE.OPEN_BOOTSTRAP_DEVICE_NOT_OPEN";
inline constexpr std::string_view kOpenBootstrapUnreadableCode = "DATABASE.OPEN_BOOTSTRAP_UNREADABLE";  // short file or I/O failure
inline constexpr std::string_view kOpenBootstrapResourceExhaustedCode = "DATABASE.OPEN_BOOTSTRAP_RESOURCE_EXHAUSTED";
// Page-zero region causes.
inline constexpr std::string_view kOpenPageZeroBootstrapInvalidCode = "DATABASE.OPEN_PAGE_ZERO_BOOTSTRAP_INVALID";
inline constexpr std::string_view kOpenPageZeroCommonHeaderInvalidCode = "DATABASE.OPEN_PAGE_ZERO_COMMON_HEADER_INVALID";
inline constexpr std::string_view kOpenPageZeroFamilyInvalidCode = "DATABASE.OPEN_PAGE_ZERO_FAMILY_INVALID";
inline constexpr std::string_view kOpenPageZeroIntegrityMismatchCode = "DATABASE.OPEN_PAGE_ZERO_INTEGRITY_MISMATCH";
inline constexpr std::string_view kOpenPageZeroHashProviderFailedCode = "DATABASE.OPEN_PAGE_ZERO_HASH_PROVIDER_FAILED";
inline constexpr std::string_view kOpenPageZeroCapacityInvalidCode = "DATABASE.OPEN_PAGE_ZERO_CAPACITY_INVALID";
inline constexpr std::string_view kOpenPageZeroRootDirectoryInvalidCode = "DATABASE.OPEN_PAGE_ZERO_ROOT_DIRECTORY_INVALID";
inline constexpr std::string_view kOpenPageZeroRootMissingCode = "DATABASE.OPEN_PAGE_ZERO_ROOT_MISSING";
inline constexpr std::string_view kOpenPageZeroChangedDuringReadCode = "DATABASE.OPEN_PAGE_ZERO_CHANGED_DURING_READ";
inline constexpr std::string_view kOpenPageZeroDeviceNotOpenCode = "DATABASE.OPEN_PAGE_ZERO_DEVICE_NOT_OPEN";
inline constexpr std::string_view kOpenPageZeroUnreadableCode = "DATABASE.OPEN_PAGE_ZERO_UNREADABLE";
inline constexpr std::string_view kOpenPageZeroResourceExhaustedCode = "DATABASE.OPEN_PAGE_ZERO_RESOURCE_EXHAUSTED";
inline constexpr std::string_view kOpenPageZeroBackingInvalidCode = "DATABASE.OPEN_PAGE_ZERO_BACKING_INVALID";
// Root-set cause (owner Q3 ratification 2026-12-01): a serving native database must carry root kinds 22, 23 and 24.
inline constexpr std::string_view kOpenRootSetIncompleteCode = "DATABASE.OPEN_ROOT_SET_INCOMPLETE";
inline constexpr std::string_view kOpenDecryptionUnavailableCode = "DATABASE.OPEN_DECRYPTION_UNAVAILABLE";
// Temporary (S3a exit): a valid native file is discovered and its ownership
// released; serving a native database is S3b-S3f.
inline constexpr std::string_view kOpenNativeRuntimePendingCode = "DATABASE.OPEN_NATIVE_RUNTIME_PENDING";
// Owner Q258 = 1: lifecycle operations with no native version yet.
inline constexpr std::string_view kLifecycleOperationUnavailableCode = "DATABASE.LIFECYCLE_OPERATION_UNAVAILABLE";
// Owner 2026-11-16: every legacy create route refuses.
inline constexpr std::string_view kCreateLegacyFormatRefusedCode = "DATABASE.CREATE_LEGACY_FORMAT_REFUSED";

inline const char* FilespaceBootstrapErrorName(disk::FilespaceBootstrapError error) noexcept {
  using E = disk::FilespaceBootstrapError;
  switch (error) {
    case E::none: return "none";
    case E::invalid_framing: return "invalid_framing";
    case E::reserved_nonzero: return "reserved_nonzero";
    case E::digest_mismatch: return "digest_mismatch";
    case E::hash_provider_failure: return "hash_provider_failure";
    case E::invalid_identity: return "invalid_identity";
    case E::unsupported_page_profile: return "unsupported_page_profile";
    case E::unsupported_format_generation: return "unsupported_format_generation";
    case E::unknown_flags: return "unknown_flags";
    case E::unsupported_checksum_profile: return "unsupported_checksum_profile";
    case E::invalid_role: return "invalid_role";
    case E::invalid_state: return "invalid_state";
    case E::invalid_encryption_profile: return "invalid_encryption_profile";
    case E::binding_mismatch: return "binding_mismatch";
    case E::device_not_open: return "device_not_open";
    case E::io_failure: return "io_failure";
    case E::resource_exhausted: return "resource_exhausted";
  }
  return "unknown";
}

inline const char* FilespacePageZeroErrorName(disk::FilespacePageZeroError error) noexcept {
  using E = disk::FilespacePageZeroError;
  switch (error) {
    case E::none: return "none";
    case E::invalid_bootstrap: return "invalid_bootstrap";
    case E::invalid_common_header: return "invalid_common_header";
    case E::invalid_family: return "invalid_family";
    case E::integrity_mismatch: return "integrity_mismatch";
    case E::hash_provider_failure: return "hash_provider_failure";
    case E::invalid_capacity: return "invalid_capacity";
    case E::invalid_root_directory: return "invalid_root_directory";
    case E::required_root_missing: return "required_root_missing";
    case E::probe_changed: return "probe_changed";
    case E::device_not_open: return "device_not_open";
    case E::io_failure: return "io_failure";
    case E::resource_exhausted: return "resource_exhausted";
    case E::invalid_backing: return "invalid_backing";
  }
  return "unknown";
}

// One code per bootstrap cause (see the constants above).
inline std::string_view OpenCodeForBootstrapError(disk::FilespaceBootstrapError error) noexcept {
  using E = disk::FilespaceBootstrapError;
  switch (error) {
    case E::none: return {};
    case E::invalid_framing: return kOpenBootstrapFramingInvalidCode;
    case E::reserved_nonzero: return kOpenBootstrapReservedNonzeroCode;
    case E::digest_mismatch: return kOpenBootstrapDigestMismatchCode;
    case E::hash_provider_failure: return kOpenBootstrapHashProviderFailedCode;
    case E::invalid_identity: return kOpenBootstrapIdentityInvalidCode;
    case E::unsupported_page_profile: return kOpenPageProfileUnsupportedCode;
    case E::unsupported_format_generation: return kOpenFormatGenerationUnsupportedCode;
    case E::unknown_flags: return kOpenBootstrapFlagsUnknownCode;
    case E::unsupported_checksum_profile: return kOpenChecksumProfileUnsupportedCode;
    case E::invalid_role: return kOpenBootstrapRoleInvalidCode;
    case E::invalid_state: return kOpenBootstrapStateInvalidCode;
    case E::invalid_encryption_profile: return kOpenEncryptionProfileInvalidCode;
    case E::binding_mismatch: return kOpenBootstrapBindingMismatchCode;
    case E::device_not_open: return kOpenBootstrapDeviceNotOpenCode;
    case E::io_failure: return kOpenBootstrapUnreadableCode;
    case E::resource_exhausted: return kOpenBootstrapResourceExhaustedCode;
  }
  return kOpenBootstrapFramingInvalidCode;
}
// One code per page-zero cause.
inline std::string_view OpenCodeForPageZeroError(disk::FilespacePageZeroError error) noexcept {
  using E = disk::FilespacePageZeroError;
  switch (error) {
    case E::none: return {};
    case E::invalid_bootstrap: return kOpenPageZeroBootstrapInvalidCode;
    case E::invalid_common_header: return kOpenPageZeroCommonHeaderInvalidCode;
    case E::invalid_family: return kOpenPageZeroFamilyInvalidCode;
    case E::integrity_mismatch: return kOpenPageZeroIntegrityMismatchCode;
    case E::hash_provider_failure: return kOpenPageZeroHashProviderFailedCode;
    case E::invalid_capacity: return kOpenPageZeroCapacityInvalidCode;
    case E::invalid_root_directory: return kOpenPageZeroRootDirectoryInvalidCode;
    case E::required_root_missing: return kOpenPageZeroRootMissingCode;
    case E::probe_changed: return kOpenPageZeroChangedDuringReadCode;
    case E::device_not_open: return kOpenPageZeroDeviceNotOpenCode;
    case E::io_failure: return kOpenPageZeroUnreadableCode;
    case E::resource_exhausted: return kOpenPageZeroResourceExhaustedCode;
    case E::invalid_backing: return kOpenPageZeroBackingInvalidCode;
  }
  return kOpenPageZeroFamilyInvalidCode;
}

enum class NativeOpenDiscoveryError : std::uint8_t {
  none,
  decryption_unavailable,  // a key was supplied (Q253); nothing opened
  open_failed,             // the device open refused (missing, owned, access)
  bootstrap_invalid,       // the first block is not a native bootstrap
  page_zero_invalid,       // the bootstrap is native, page zero is not valid
  close_failed,
};

// SEARCH_KEY: SB_CLARIFY_EXTENT_LONGER_THAN_DECLARED (native growth S5, owner Q1 = R2, 2026-12-03). Page zero's total_pages is the only commit of a
// growth, so an ordinary open ACCEPTS a file longer than page zero declares and REPORTS the unaccounted tail as a MESSAGE VECTOR: a stable code,
// the UUIDs of the filespace and its page zero, and the values; the parser renders the user-facing message in the session's language (the engine
// renders no text). It is informational, never an error; the next growth discards the tail. A file shorter than declared stays a refusal.
inline constexpr std::string_view kOpenUnaccountedTailCode = "STORAGE.GROWTH.UNACCOUNTED_TAIL";
struct NativeOpenExtentVector {
  bool observed = false;                    // the file length was read
  bool unaccounted_tail = false;            // file length > total_pages * page size
  core::platform::Uuid filespace_uuid, page_zero_uuid;
  std::uint64_t declared_bytes = 0, observed_bytes = 0, unaccounted_bytes = 0, unaccounted_pages = 0, trailing_partial_bytes = 0;
  std::string_view code() const noexcept { return unaccounted_tail ? kOpenUnaccountedTailCode : std::string_view{}; }
};

struct NativeOpenDiscoveryResult {
  NativeOpenDiscoveryError error = NativeOpenDiscoveryError::open_failed;
  NativeOpenExtentVector extent;  // NEW (S5): filled by a successful discovery
  // The refusal code: one distinct code per bootstrap / page-zero cause (OpenCodeFor...Error; OLD: kOpenNotAValidDatabaseCode),
  // kOpenDecryptionUnavailableCode for a key, the device's own diagnostic code
  // for an open/close refusal (it is already specific, e.g. an owned file).
  std::string code;
  // bootstrap:<error> | page_zero:<error> | native_open_refused | ...
  std::string detail;
  std::optional<disk::FilespacePageZero> page_zero;
  // SEARCH_KEY: SB_OPEN_MISSING_KEEPS_ABI_CONTRACT (owner Q272 = 1, 2026-11-18).
  // On open_failed from the path form: the device's typed diagnostic (e.g.
  // SB-STORAGE-DISK-OPEN-MISSING), so an entry point can keep its own
  // contract for a file that is missing or cannot be opened (the ABI's
  // ENGINE.OPEN.PATH_INVALID / database_source_unavailable with the typed
  // source) and use the discovery code only for a file that exists but is
  // not a valid native database.
  std::optional<core::platform::DiagnosticRecord> device_diagnostic;
  bool ok() const noexcept { return error == NativeOpenDiscoveryError::none && page_zero.has_value(); }
};

// Reads the first block, then the rest of page zero, from a device the caller
// already opened (natively owned, or served from a native owner). Never writes,
// never closes or reopens the caller's device.
inline NativeOpenDiscoveryResult DiscoverNativeDatabaseOnOpenDevice(disk::FileDevice& device) {
  NativeOpenDiscoveryResult result;
  const auto bootstrap = disk::ReadFilespaceBootstrapFromOpenDevice(device);
  if (!bootstrap.ok()) {
    result.error = NativeOpenDiscoveryError::bootstrap_invalid;
    result.code = std::string(OpenCodeForBootstrapError(bootstrap.error));  // OLD: kOpenNotAValidDatabaseCode
    result.detail = std::string("bootstrap:") + FilespaceBootstrapErrorName(bootstrap.error);
    return result;
  }
  auto zero = disk::ReadFilespacePageZeroFromOpenDevice(device);
  if (!zero.ok()) {
    result.error = NativeOpenDiscoveryError::page_zero_invalid;
    result.code = std::string(OpenCodeForPageZeroError(zero.error));  // OLD: kOpenNotAValidDatabaseCode
    result.detail = std::string("page_zero:") + FilespacePageZeroErrorName(zero.error);
    return result;
  }
  result.error = NativeOpenDiscoveryError::none;
  if (const auto size = device.Size(); size.ok() && zero.record) {
    const std::uint64_t page = zero.record->bootstrap.page_size_bytes;
    result.extent.observed = true;
    result.extent.filespace_uuid = zero.record->bootstrap.filespace_uuid;
    result.extent.page_zero_uuid = zero.record->page_uuid;
    result.extent.declared_bytes = zero.record->total_pages * page;
    result.extent.observed_bytes = size.size_bytes;
    if (size.size_bytes > result.extent.declared_bytes) {
      result.extent.unaccounted_tail = true;
      result.extent.unaccounted_bytes = size.size_bytes - result.extent.declared_bytes;
      result.extent.unaccounted_pages = result.extent.unaccounted_bytes / page;
      result.extent.trailing_partial_bytes = result.extent.unaccounted_bytes % page;
    }
  }
  result.page_zero = std::move(zero.record);
  return result;
}

// Path form for callers that hold no owner: opens the file read-only with
// native data-file ownership (no lock file, flock on the data descriptor),
// discovers, closes (releasing the flock). A refused open names the device's
// own code. `decryption_key_supplied` refuses first (Q253).
inline NativeOpenDiscoveryResult DiscoverNativeDatabaseAtPath(const std::string& path,
                                                              bool decryption_key_supplied = false) {
  NativeOpenDiscoveryResult result;
  if (decryption_key_supplied) {
    result.error = NativeOpenDiscoveryError::decryption_unavailable;
    result.code = std::string(kOpenDecryptionUnavailableCode);
    result.detail = "decryption_translator_not_implemented";
    return result;
  }
  disk::FileDevice device;
  const auto opened = device.Open(path, disk::FileOpenMode::open_existing_read_only,
                                  disk::DatabaseFileOwnership::native_data_file);
  if (!opened.ok()) {
    result.error = NativeOpenDiscoveryError::open_failed;
    result.code = opened.diagnostic.diagnostic_code.empty() ? std::string("SB-STORAGE-DISK-OPEN-FAILED")
                                                            : opened.diagnostic.diagnostic_code;
    result.detail = "native_open_refused";
    result.device_diagnostic = opened.diagnostic;  // Q272 = 1
    return result;
  }
  result = DiscoverNativeDatabaseOnOpenDevice(device);
  const auto closed = device.Close();
  if (!closed.ok() && result.ok()) {
    result.error = NativeOpenDiscoveryError::close_failed;
    result.code = closed.diagnostic.diagnostic_code;
    result.detail = "native_close_failed";
    result.page_zero.reset();
  }
  return result;
}

}  // namespace scratchbird::storage::database
