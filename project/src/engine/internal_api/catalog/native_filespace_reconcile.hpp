// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "catalog_filespace_constants.hpp"
#include <array>
#include <cstdint>
#include <optional>

namespace scratchbird::engine::internal_api {
// SEARCH_KEY: SB_FILESPACE_RECONCILE (filespace catalog P2; owner decisions 2026-12-06 Q2 + Q8: state authority). A member is described by three observers:
// the catalog row (MGA state), the directory slot (physical, in the active primary) and the member file. The directory is the authority for the member's
// CURRENT role/state; the pair (catalog state, directory state) must be one of the per-operation legal pairs below, any other combination is
// AMBIGUOUS. Pure functions, no I/O: the opener classifies and never repairs (the lifecycle worker resumes interrupted operations, a later phase).
// Registry state codes (catalog_filespace_constants.hpp): 1 online, 2 read_only, 3 detached, 4 archived, 5 dropped, 6 creating, 7 initializing,
// 8 maintenance, 9 moving, 10 relocating_objects, 11 promoting, 12 demoting, 13 detaching, 14 drop_pending, 15 quarantine.
enum class FilespaceMemberStatus : std::uint8_t { absent, verifies, identity_wrong, short_file };
enum class FilespaceReconcileClass : std::uint8_t {
  nothing,                // neither the catalog nor the directory knows the member (nothing to classify)
  consistent,             // catalog state == directory state in a state a member can rest in, the member verifies
  add_started,            // catalog creating, directory absent
  add_formatted,          // catalog creating, directory initializing, member verifies
  add_catalog_ahead,      // catalog online, directory initializing, member verifies
  state_catalog_ahead,    // catalog S2, directory S1, S1 -> S2 one legal step, member verifies
  drop_started,           // catalog drop_pending, directory still another state
  drop_directory_marked,  // catalog drop_pending, directory drop_pending
  drop_slot_removed,      // catalog drop_pending, directory absent
  dropped,                // catalog dropped, directory absent (tombstone)
  orphan_member,          // directory present, catalog absent or dropped
  directory_behind,       // catalog online, directory absent, member verifies
  member_unverified,      // the (catalog, directory) pair is a legal one that needs a verifying member, and the member does not verify
  ambiguous               // any other combination: quarantine, never repair
};
constexpr const char* FilespaceReconcileClassName(FilespaceReconcileClass c) noexcept {
  switch (c) {
    case FilespaceReconcileClass::nothing: return "nothing";
    case FilespaceReconcileClass::consistent: return "consistent";
    case FilespaceReconcileClass::add_started: return "add_started";
    case FilespaceReconcileClass::add_formatted: return "add_formatted";
    case FilespaceReconcileClass::add_catalog_ahead: return "add_catalog_ahead";
    case FilespaceReconcileClass::state_catalog_ahead: return "state_catalog_ahead";
    case FilespaceReconcileClass::drop_started: return "drop_started";
    case FilespaceReconcileClass::drop_directory_marked: return "drop_directory_marked";
    case FilespaceReconcileClass::drop_slot_removed: return "drop_slot_removed";
    case FilespaceReconcileClass::dropped: return "dropped";
    case FilespaceReconcileClass::orphan_member: return "orphan_member";
    case FilespaceReconcileClass::directory_behind: return "directory_behind";
    case FilespaceReconcileClass::member_unverified: return "member_unverified";
    case FilespaceReconcileClass::ambiguous: return "ambiguous";
  }
  return "unknown";
}
// The state transitions a command may perform (design 3.4), on registry codes. Everything else is illegal.
constexpr bool FilespaceTransitionAllowed(unsigned from, unsigned to) noexcept {
  using S = core::catalog::CatalogFilespaceState;
  const auto is = [](unsigned v, S s) { return v == static_cast<unsigned>(s); };
  if (from == to) return false;
  if (!core::catalog::IsRegisteredCatalogFilespaceState(from) || !core::catalog::IsRegisteredCatalogFilespaceState(to)) return false;
  if (is(to, S::quarantine)) return true;  // any -> quarantine
  if (is(from, S::creating)) return is(to, S::initializing);
  if (is(from, S::initializing)) return is(to, S::online) || is(to, S::read_only);
  if (is(from, S::online))
    return is(to, S::read_only) || is(to, S::maintenance) || is(to, S::detaching) || is(to, S::moving) || is(to, S::drop_pending);
  if (is(from, S::read_only)) return is(to, S::online) || is(to, S::drop_pending);
  if (is(from, S::maintenance)) return is(to, S::online);
  if (is(from, S::detaching)) return is(to, S::detached);
  if (is(from, S::detached)) return is(to, S::online) || is(to, S::drop_pending);
  if (is(from, S::moving)) return is(to, S::online);
  if (is(from, S::drop_pending)) return is(to, S::dropped);
  if (is(from, S::quarantine)) return is(to, S::online) || is(to, S::read_only) || is(to, S::detached);
  return false;  // dropped, archived, relocating_objects, promoting, demoting have no command exit here
}
// Classifies one member. `catalog` and `directory` are the states of the visible catalog row and of the directory slot (absent = nullopt);
// `member` is the verification outcome of the member file (the file's own verification is a later phase: P3; an unsupplied file is `absent`).
constexpr FilespaceReconcileClass ClassifyFilespace(std::optional<unsigned> catalog, std::optional<unsigned> directory, FilespaceMemberStatus member) noexcept {
  using S = core::catalog::CatalogFilespaceState;
  using C = FilespaceReconcileClass;
  const auto n = [](S s) { return static_cast<unsigned>(s); };
  const bool verifies = member == FilespaceMemberStatus::verifies;
  const auto needs_member = [&](C c) { return verifies ? c : C::member_unverified; };
  if (catalog && !core::catalog::IsRegisteredCatalogFilespaceState(*catalog)) return C::ambiguous;
  if (directory && !core::catalog::IsRegisteredCatalogFilespaceState(*directory)) return C::ambiguous;
  if (!catalog && !directory) return C::nothing;
  if (!catalog || *catalog == n(S::dropped)) {
    if (directory) return C::orphan_member;
    return catalog ? C::dropped : C::nothing;
  }
  const unsigned c = *catalog;
  if (c == n(S::drop_pending)) {
    if (!directory) return C::drop_slot_removed;
    return *directory == n(S::drop_pending) ? C::drop_directory_marked : C::drop_started;
  }
  if (c == n(S::creating)) {
    if (!directory) return member == FilespaceMemberStatus::identity_wrong ? C::ambiguous : C::add_started;
    if (*directory == n(S::initializing)) return needs_member(C::add_formatted);
    return C::ambiguous;
  }
  if (!directory) return c == n(S::online) ? needs_member(C::directory_behind) : C::ambiguous;
  const unsigned d = *directory;
  if (c == d) {
    // States a member can rest in with the catalog and the directory agreeing.
    if (c == n(S::initializing)) return C::ambiguous;
    return needs_member(C::consistent);
  }
  if (c == n(S::online) && d == n(S::initializing)) return needs_member(C::add_catalog_ahead);
  if (FilespaceTransitionAllowed(d, c)) return needs_member(C::state_catalog_ahead);
  return C::ambiguous;
}
// What an opener may do with a member in a directory state (design 4.2).
enum class FilespaceAdmission : std::uint8_t { read_write, read_only, fenced_read_only, not_opened };
constexpr FilespaceAdmission AdmissionForDirectoryState(unsigned state) noexcept {
  using S = core::catalog::CatalogFilespaceState;
  if (state == static_cast<unsigned>(S::online)) return FilespaceAdmission::read_write;
  if (state == static_cast<unsigned>(S::read_only)) return FilespaceAdmission::read_only;
  if (state == static_cast<unsigned>(S::maintenance) || state == static_cast<unsigned>(S::moving) ||
      state == static_cast<unsigned>(S::relocating_objects) || state == static_cast<unsigned>(S::promoting) ||
      state == static_cast<unsigned>(S::demoting) || state == static_cast<unsigned>(S::detaching))
    return FilespaceAdmission::fenced_read_only;
  return FilespaceAdmission::not_opened;
}
}  // namespace scratchbird::engine::internal_api
