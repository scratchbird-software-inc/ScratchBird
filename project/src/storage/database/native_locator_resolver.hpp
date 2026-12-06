// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace scratchbird::storage::database {
// SEARCH_KEY: SB_FILESPACE_LOCATOR_RESOLVER (filespace catalog P3; owner decisions 2026-12-06 Q4/Q36/Q37; spec annotation SB_CLARIFY_FILESPACE_LOCATOR).
// The ONLY place where a locator row's bytes (DATA, never an identifier) become a file path. Pure resolution plus read-only inspection; it opens nothing,
// creates nothing and never invents a name. Locator kinds (catalog_filespace_locator_codec.hpp): 1 relative to the ROOT file's directory, 2 absolute path,
// 3 block device. The data policy default admits ONLY kind 1 (a locator that resolves INSIDE the root file's directory); kinds 2 and 3 need an extra
// right whose ENFORCEMENT is P4/P7, here the policy is a value the caller passes. A `..` component is refused in EVERY kind (not only an escaping one),
// a symbolic link anywhere on a kind-1 path is refused (no symlink escape), and a kind-1 target must be a regular file. LIMIT (recorded, not hidden):
// the checks and the later open are two system calls; a path swapped in between is caught by the open's own checks (identity of the opened file), not here.
struct LocatorPolicy {
  bool allow_absolute = false;      // kind 2 (needs the extra right; the right is checked elsewhere)
  bool allow_block_device = false;  // kind 3 (same)
};
enum class LocatorResolveError : std::uint8_t {
  none,
  empty,                       // no bytes, or no path component after normalising separators
  contains_nul,                // a NUL byte inside the bytes
  too_long,                    // more than 4096 bytes
  kind_unsupported,            // kind 0, 4 (reserved URI) or unregistered
  absolute_denied,             // kind 2 and the policy does not allow it
  device_denied,               // kind 3 and the policy does not allow it
  relative_is_absolute,        // kind 1 bytes begin with a separator
  absolute_is_relative,        // kind 2 bytes do not begin with a separator
  parent_component,            // a `..` component (any kind)
  symlink_component,           // a symbolic link on a kind-1 path (an escape is not distinguished from an inside link: both refused)
  root_directory_unresolvable, // the root file's directory cannot be resolved
  not_found,                   // a component or the target does not exist
  not_regular_file,            // kind 1/2 target is not a regular file
  not_block_device,            // kind 3 target is not a block device
  inspect_failed               // a stat failed for another reason
};
constexpr const char* LocatorResolveErrorName(LocatorResolveError e) noexcept {
  switch (e) {
    case LocatorResolveError::none: return "none";
    case LocatorResolveError::empty: return "empty";
    case LocatorResolveError::contains_nul: return "contains_nul";
    case LocatorResolveError::too_long: return "too_long";
    case LocatorResolveError::kind_unsupported: return "kind_unsupported";
    case LocatorResolveError::absolute_denied: return "absolute_denied";
    case LocatorResolveError::device_denied: return "device_denied";
    case LocatorResolveError::relative_is_absolute: return "relative_is_absolute";
    case LocatorResolveError::absolute_is_relative: return "absolute_is_relative";
    case LocatorResolveError::parent_component: return "parent_component";
    case LocatorResolveError::symlink_component: return "symlink_component";
    case LocatorResolveError::root_directory_unresolvable: return "root_directory_unresolvable";
    case LocatorResolveError::not_found: return "not_found";
    case LocatorResolveError::not_regular_file: return "not_regular_file";
    case LocatorResolveError::not_block_device: return "not_block_device";
    case LocatorResolveError::inspect_failed: return "inspect_failed";
  }
  return "unknown";
}
struct LocatorResolution {
  LocatorResolveError error = LocatorResolveError::inspect_failed;
  std::string path;            // the resolved path (valid when error == none)
  std::uint64_t device = 0;    // st_dev and st_ino of the target, for duplicate detection BEFORE any lock is taken
  std::uint64_t inode = 0;
  bool ok() const noexcept { return error == LocatorResolveError::none; }
};
LocatorResolution ResolveLocator(std::string_view root_file_path, std::uint16_t kind, std::span<const unsigned char> bytes,
                                 const LocatorPolicy& policy) noexcept;
}  // namespace scratchbird::storage::database
