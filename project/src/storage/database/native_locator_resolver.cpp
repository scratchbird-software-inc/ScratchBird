// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "native_locator_resolver.hpp"
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <new>
#include <sys/stat.h>
#include <vector>

namespace scratchbird::storage::database {
namespace {
using E = LocatorResolveError;
LocatorResolution Fail(E e) { LocatorResolution r; r.error = e; return r; }
}  // namespace

LocatorResolution ResolveLocator(std::string_view root_file_path, std::uint16_t kind, std::span<const unsigned char> bytes,
                                 const LocatorPolicy& policy) noexcept {
  try {
    if (bytes.empty()) return Fail(E::empty);
    if (bytes.size() > 4096) return Fail(E::too_long);
    for (const auto b : bytes) if (b == 0) return Fail(E::contains_nul);
    if (kind != 1 && kind != 2 && kind != 3) return Fail(E::kind_unsupported);
    if (kind == 2 && !policy.allow_absolute) return Fail(E::absolute_denied);
    if (kind == 3 && !policy.allow_block_device) return Fail(E::device_denied);
    const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (kind == 1 && text.front() == '/') return Fail(E::relative_is_absolute);
    if (kind != 1 && text.front() != '/') return Fail(E::absolute_is_relative);
    // Components: empty ones (doubled separators) and `.` are ignorable, `..` is refused in every kind.
    std::vector<std::string> parts;
    for (std::size_t at = 0; at <= text.size();) {
      const auto next = text.find('/', at);
      const auto end = next == std::string::npos ? text.size() : next;
      const auto part = text.substr(at, end - at);
      if (part == "..") return Fail(E::parent_component);
      if (!part.empty() && part != ".") parts.push_back(part);
      if (next == std::string::npos) break;
      at = next + 1;
    }
    if (parts.empty()) return Fail(E::empty);
    std::string current;
    if (kind == 1) {
      // The ROOT file's directory, resolved (the root file's own path may sit behind links; the directory is the anchor, never the locator's business).
      std::string root(root_file_path);
      const auto slash = root.find_last_of('/');
      const std::string directory = slash == std::string::npos ? std::string(".") : slash == 0 ? std::string("/") : root.substr(0, slash);
      char resolved[PATH_MAX];
      if (::realpath(directory.c_str(), resolved) == nullptr) return Fail(E::root_directory_unresolvable);
      current = resolved;
    }
    struct stat st {};
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (kind == 1) {
        if (current.empty() || current.back() != '/') current += '/';
        current += parts[i];
      } else {
        current += '/';
        current += parts[i];
      }
      if (::lstat(current.c_str(), &st) != 0) return Fail(errno == ENOENT || errno == ENOTDIR ? E::not_found : E::inspect_failed);
      const bool last = i + 1 == parts.size();
      if (kind == 1 && S_ISLNK(st.st_mode)) return Fail(E::symlink_component);
      if (!last && !S_ISDIR(st.st_mode) && !(kind != 1 && S_ISLNK(st.st_mode))) return Fail(E::not_found);
    }
    if (kind != 1 && S_ISLNK(st.st_mode)) {
      // An absolute locator that the policy admits may name a link; the target decides.
      if (::stat(current.c_str(), &st) != 0) return Fail(errno == ENOENT ? E::not_found : E::inspect_failed);
    }
    if (kind == 3) {
      if (!S_ISBLK(st.st_mode)) return Fail(E::not_block_device);
    } else if (!S_ISREG(st.st_mode)) {
      return Fail(E::not_regular_file);
    }
    LocatorResolution out;
    out.error = E::none;
    out.path = std::move(current);
    out.device = static_cast<std::uint64_t>(st.st_dev);
    out.inode = static_cast<std::uint64_t>(st.st_ino);
    return out;
  } catch (const std::bad_alloc&) {
    return Fail(E::inspect_failed);
  } catch (...) {
    return Fail(E::inspect_failed);
  }
}
}  // namespace scratchbird::storage::database
