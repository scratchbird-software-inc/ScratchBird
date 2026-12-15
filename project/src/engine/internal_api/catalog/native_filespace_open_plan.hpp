// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "native_filespace_reconcile.hpp"
#include "native_filespace_directory.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace scratchbird::engine::internal_api {
// SEARCH_KEY: SB_FILESPACE_OPEN_PLAN (filespace catalog P3; owner decisions 2026-12-06 Q23-Q25). The per-member OUTCOME of an open, decided from three
// observers (catalog row state, directory slot, whether the member file is supplied) by the one table in native_filespace_reconcile.hpp plus the owner's
// open rules. PURE: no I/O, no repair; it is used by the pre-adoption read (discovery: which members must be opened) and by the capture-based open
// verification (final: every serving member was supplied). A member is identified by its UUID only; names never appear here.
struct FilespaceManifestFact {
  core::platform::Uuid filespace_uuid;
  unsigned state = 0;                // registered catalog state code
  core::platform::Uuid locator_uuid; // nil for the first filespace
};
struct FilespaceLocatorFact {
  core::platform::Uuid locator_uuid;
  core::platform::Uuid filespace_uuid;
  std::uint16_t kind = 0;
  std::vector<core::platform::byte> bytes;  // DATA: never an identifier
};
enum class FilespaceDisposition : std::uint8_t {
  admit,                     // supplied and verified: a member of the cohort
  needs_open,                // discovery only: would be admitted, not supplied yet
  not_opened,                // safely unavailable by state (detached, archived, dropped, creating, quarantine, interrupted add/drop): open continues
  orphan,                    // directory slot with no live catalog row: not opened for allocation, reported FILESPACE.ORPHAN_MEMBER
  acknowledged_unavailable,  // the operator accepted it as unavailable (as data): offline, restricted open
  shadow_unavailable,        // a shadow (role 2/15): never opened by P3 (mirroring is P8); degraded, never a refusal
  refused                    // the open refuses (reason says which cause)
};
enum class FilespaceRefusalReason : std::uint8_t {
  none,
  reconcile_class,       // the pair class refuses (see klass)
  member_not_supplied,   // a consistent serving member that the open did not supply
  locator_row_absent,    // the member must be opened and its catalog row names no locator row
  root_not_serving       // the root's class is consistent but its directory state does not admit service
};
struct FilespaceMemberOutcome {
  core::platform::Uuid filespace_uuid;
  std::optional<unsigned> catalog_state, directory_state;
  FilespaceReconcileClass klass = FilespaceReconcileClass::nothing;
  FilespaceDisposition disposition = FilespaceDisposition::not_opened;
  FilespaceRefusalReason refusal = FilespaceRefusalReason::none;
  FilespaceAdmission admission = FilespaceAdmission::not_opened;
  bool is_root = false, is_shadow = false, supplied = false;
  unsigned role = 0;
  std::uint32_t page_size_bytes = 0;
  std::uint64_t floor_pages = 0;
  core::platform::Uuid profile_uuid, locator_uuid;
  std::uint16_t locator_kind = 0;
  std::vector<core::platform::byte> locator_bytes;
};
constexpr const char* FilespaceDispositionName(FilespaceDisposition d) noexcept {
  switch (d) {
    case FilespaceDisposition::admit: return "admit";
    case FilespaceDisposition::needs_open: return "needs_open";
    case FilespaceDisposition::not_opened: return "not_opened";
    case FilespaceDisposition::orphan: return "orphan";
    case FilespaceDisposition::acknowledged_unavailable: return "acknowledged_unavailable";
    case FilespaceDisposition::shadow_unavailable: return "shadow_unavailable";
    case FilespaceDisposition::refused: return "refused";
  }
  return "unknown";
}
// The heap-free DECISION for one member: the whole table in one place (used by the plan below AND by the allocation-free open verification). Inputs are
// values; nothing is looked up here. `catalog`/`directory` = states (nullopt: absent); `supplied` = the open supplies the member's file; `acknowledged` = the
// operator listed it as unavailable (never honoured for the root); `discovery` = an unsupplied serving member is `needs_open`, not a refusal.
struct FilespaceMemberDecision {
  FilespaceReconcileClass klass = FilespaceReconcileClass::nothing;
  FilespaceDisposition disposition = FilespaceDisposition::not_opened;
  FilespaceRefusalReason refusal = FilespaceRefusalReason::none;
  FilespaceAdmission admission = FilespaceAdmission::not_opened;
  bool present = false;  // false: nothing to report (neither the catalog nor the directory knows the member)
};
constexpr FilespaceMemberDecision DecideFilespaceMember(std::optional<unsigned> catalog, std::optional<unsigned> directory, bool is_root, bool is_shadow,
                                                        bool supplied, bool acknowledged, bool discovery) noexcept {
  using C = FilespaceReconcileClass;
  using D = FilespaceDisposition;
  using R = FilespaceRefusalReason;
  FilespaceMemberDecision m;
  m.admission = directory ? AdmissionForDirectoryState(*directory) : FilespaceAdmission::not_opened;
  // The pair class, assuming the member file verifies: the file dimension has its own refusal codes (the open of the member).
  m.klass = ClassifyFilespace(catalog, directory, FilespaceMemberStatus::verifies);
  if (m.klass == C::nothing) return m;
  m.present = true;
  const auto refuse = [&](R why) { m.disposition = D::refused; m.refusal = why; };
  acknowledged = acknowledged && !is_root;
  if (is_root) {
    if (m.klass != C::consistent) refuse(R::reconcile_class);
    // OLD: any root admission other than read_write refused (root_not_serving). NEW (SU-1, owner 2026-12-12 A-11 = a): a root in the
    // durable read_only state (2) is an ordinary read state and OPENS; the write gate never opens it, so its sessions are simulated.
    else if (m.admission != FilespaceAdmission::read_write && m.admission != FilespaceAdmission::read_only) refuse(R::root_not_serving);
    else m.disposition = D::admit;
    return m;
  }
  if (is_shadow) { m.disposition = D::shadow_unavailable; return m; }
  switch (m.klass) {
    case C::orphan_member: m.disposition = D::orphan; break;
    case C::dropped: case C::drop_started: case C::drop_directory_marked: case C::drop_slot_removed:
    case C::add_started: case C::add_formatted: case C::add_catalog_ahead:
      m.disposition = D::not_opened; break;
    case C::consistent:
      if (m.admission == FilespaceAdmission::not_opened) m.disposition = D::not_opened;
      else if (acknowledged) m.disposition = D::acknowledged_unavailable;
      else if (supplied) m.disposition = D::admit;
      else if (discovery) m.disposition = D::needs_open;
      else refuse(R::member_not_supplied);
      break;
    case C::nothing: break;
    case C::state_catalog_ahead: case C::directory_behind: case C::member_unverified: case C::ambiguous:
      if (acknowledged) m.disposition = D::acknowledged_unavailable; else refuse(R::reconcile_class);
      break;
  }
  return m;
}
struct FilespacePlanInput {
  std::span<const storage::page::NativeFilespaceDirectoryRecord> directory;
  std::span<const FilespaceManifestFact> manifests;
  std::span<const FilespaceLocatorFact> locators;
  core::platform::Uuid root;                                // the active primary
  std::span<const core::platform::Uuid> supplied;           // members the open supplied (always contains the root)
  std::span<const core::platform::Uuid> accepted_unavailable;  // the operator's acknowledgement, as data
  bool discovery = false;                                   // true: an unsupplied serving member is `needs_open`, not a refusal
};
struct FilespacePlan {
  bool built = false;                       // false: the plan could not be built (allocation); the open refuses
  std::vector<FilespaceMemberOutcome> members;  // root first, then ascending filespace UUID
  std::vector<core::platform::Uuid> unknown_acknowledged;
  bool root_acknowledged = false;
  bool degraded_shadow = false;
  bool restricted_acknowledged = false;
  std::size_t first_refusal = static_cast<std::size_t>(-1);  // index into members, or -1
  bool ok() const noexcept { return built && first_refusal == static_cast<std::size_t>(-1) && unknown_acknowledged.empty() && !root_acknowledged; }
  std::size_t NeedsOpen() const noexcept {
    return static_cast<std::size_t>(std::count_if(members.begin(), members.end(), [](const auto& m) { return m.disposition == FilespaceDisposition::needs_open; }));
  }
};
inline FilespacePlan PlanFilespaceMembers(const FilespacePlanInput& in) noexcept {
  using C = FilespaceReconcileClass;
  using D = FilespaceDisposition;
  using R = FilespaceRefusalReason;
  FilespacePlan plan;
  try {
    std::vector<core::platform::Uuid> ids;
    ids.reserve(in.directory.size() + in.manifests.size());
    for (const auto& r : in.directory) ids.push_back(r.bootstrap.filespace_uuid);
    for (const auto& m : in.manifests) ids.push_back(m.filespace_uuid);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    // The root first (a root refusal is the most specific one), then ascending.
    const auto root_at = std::find(ids.begin(), ids.end(), in.root);
    if (root_at != ids.end()) std::rotate(ids.begin(), root_at, root_at + 1);
    const auto contains = [](std::span<const core::platform::Uuid> set, const core::platform::Uuid& id) {
      return std::find(set.begin(), set.end(), id) != set.end();
    };
    for (const auto& id : ids) {
      FilespaceMemberOutcome m;
      m.filespace_uuid = id;
      m.is_root = id == in.root;
      const storage::page::NativeFilespaceDirectoryRecord* slot = nullptr;
      for (const auto& r : in.directory) if (r.bootstrap.filespace_uuid == id) { slot = &r; break; }
      const FilespaceManifestFact* manifest = nullptr;
      for (const auto& f : in.manifests) if (f.filespace_uuid == id) { manifest = &f; break; }
      if (manifest) m.catalog_state = manifest->state;
      if (slot) {
        m.directory_state = slot->bootstrap.lifecycle_state;
        m.role = slot->bootstrap.filespace_role;
        m.page_size_bytes = slot->bootstrap.page_size_bytes;
        m.floor_pages = slot->total_pages;
        m.profile_uuid = slot->bootstrap.page_size_profile_uuid;
        m.locator_uuid = slot->locator_uuid;
        m.is_shadow = slot->bootstrap.filespace_role == 2 || slot->bootstrap.filespace_role == 15 || !slot->shadow_of_uuid.is_nil();
      }
      m.supplied = contains(in.supplied, id);
      m.admission = m.directory_state ? AdmissionForDirectoryState(*m.directory_state) : FilespaceAdmission::not_opened;
      const bool acknowledged = !m.is_root && contains(in.accepted_unavailable, id);
      const auto decision = DecideFilespaceMember(m.catalog_state, m.directory_state, m.is_root, m.is_shadow, m.supplied, acknowledged, in.discovery);
      m.klass = decision.klass;
      m.admission = decision.admission;
      m.disposition = decision.disposition;
      m.refusal = decision.refusal;
      if (!decision.present) continue;
      const auto refuse = [&](R why) { m.disposition = D::refused; m.refusal = why; };
      if (m.is_shadow && !m.is_root) plan.degraded_shadow = true;
      if (m.disposition == D::acknowledged_unavailable) plan.restricted_acknowledged = true;
      if ((m.disposition == D::needs_open || m.disposition == D::admit) && !m.is_root) {
        const FilespaceLocatorFact* found = nullptr;
        if (manifest && !manifest->locator_uuid.is_nil())
          for (const auto& l : in.locators) if (l.locator_uuid == manifest->locator_uuid && l.filespace_uuid == id) { found = &l; break; }
        if (!found) refuse(R::locator_row_absent);
        else { m.locator_uuid = found->locator_uuid; m.locator_kind = found->kind; m.locator_bytes = found->bytes; }
      }
      if (m.disposition == D::refused && plan.first_refusal == static_cast<std::size_t>(-1)) plan.first_refusal = plan.members.size();
      plan.members.push_back(std::move(m));
    }
    for (const auto& a : in.accepted_unavailable) {
      if (a == in.root) { plan.root_acknowledged = true; continue; }
      if (!std::binary_search(ids.begin() + (root_at != ids.end() ? 1 : 0), ids.end(), a)) plan.unknown_acknowledged.push_back(a);
    }
    plan.built = true;
  } catch (...) {
    plan = FilespacePlan{};
  }
  return plan;
}
}  // namespace scratchbird::engine::internal_api
