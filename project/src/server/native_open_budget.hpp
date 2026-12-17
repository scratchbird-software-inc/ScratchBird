// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_FILESPACE_OPEN_BUDGET (filespace catalog step 1; owner 2026-12-07: per-profile reader buffers, the budget is a SUM over members).
//
// The memory the multi-device open budgets, as exact integer arithmetic over (page size, page count) of every supplied member. Pure: no I/O, no
// engine state; the open (native_database_loop.cpp BuildLimits) and the unit proof (fs_open_budget) call the same function.
//
// OLD (P3): the readers' workspaces were sized at the LARGEST page profile of the cohort for EVERY reader: the hosted credential tier's two readers
// are `base_pages x leaf workspace`, where base_pages follows the ROOT's page size (a 4 KiB root: 256 base pages per MiB) and the leaf workspace the
// LARGEST profile (128 KiB: about 1.1 MiB each): 4 KiB root + 128 KiB member = 256 x 1.1 MiB x 2 readers, far past the governed memory, so the open
// refused with memory_failure (proof_r3_open_members_4096, S2 = 131072).
// NEW: every buffer is sized for the member it reads.
//   * pages of a relation are read from the member that HOLDS them (the active primary: the bootstrap closure stays there), so the page-count-
//     multiplied buffers (leaf images, tree images) use THAT member's profile; a page of a member whose size exceeds that profile is refused at the
//     page (resource_exhausted), never mis-sized;
//   * page zero is read from every member into buffers sized by the member's own region: retained images = SUM of the regions, the re-read scratch =
//     the largest single region (a count of members times a region size, never a page count times a region size);
//   * the byte budgets are a SUM over members of (the member's page-size basis + the per-page share x the member's page count).
//
// SEARCH_KEY: SB_OPEN_BUDGET_REFUSAL. Each refusal its own code (a registry of its own: this file).
#include "storage/database/native_catalog_relation_lease_reader.hpp"
#include "storage/disk/filespace_bootstrap.hpp"
#include <algorithm>
#include <cstdint>
#include <span>

namespace scratchbird::server {

struct OpenBudgetMember {
  std::uint32_t page_size = 0;   // the member's OWN page size
  std::uint64_t pages = 0;       // its declared total pages
};

enum class OpenBudgetError {
  none,
  page_profile_unsupported,  // a page size that is not a canonical profile (root or member)
  no_pages,                  // a member with zero declared pages
  overflow,                  // an exact sum does not fit in 64 bits
  ceiling_exceeded           // the governed bytes exceed the stated ceiling (ComputeOpenBudget, a caller-stated ceiling). NEW (P5a-1, SB_OPEN_STAGE_MODEL):
                             // also the live admission's detail when its need exceeds the native-storage headroom (deferred_budget_ceiling, 25)
};

constexpr const char* OpenBudgetErrorCode(OpenBudgetError e) noexcept {
  switch (e) {
    case OpenBudgetError::page_profile_unsupported: return "DATABASE.OPEN_NATIVE_BUDGET_PAGE_PROFILE_UNSUPPORTED";
    case OpenBudgetError::no_pages: return "DATABASE.OPEN_NATIVE_BUDGET_MEMBER_NO_PAGES";
    case OpenBudgetError::overflow: return "DATABASE.OPEN_NATIVE_BUDGET_OVERFLOW";
    case OpenBudgetError::ceiling_exceeded: return "DATABASE.OPEN_NATIVE_BUDGET_CEILING_EXCEEDED";
    case OpenBudgetError::none: break;
  }
  return "";
}

// All fields are exact sums over the members in the order given (the root first), the arithmetic stated in each comment.
struct OpenBudget {
  OpenBudgetError error = OpenBudgetError::none;
  std::size_t members = 0;                    // root + secondaries supplied
  std::uint64_t all_pages = 0;                // SUM pages_i
  std::uint64_t image_bytes = 0;              // SUM 8 * pages_i * size_i   (the verification image bound: an accounting bound, not memory)
  std::uint64_t retained_bytes = 0;           // SUM (NativeHostedSourceBackingBytes(size_i) + 256 * pages_i)   (the retained-image budget)
  std::uint64_t chain_backing_bytes = 0;      // SUM 1024 * pages_i   (the allocation-map chains, about 450 bytes per file page measured)
  std::size_t page_zero_bytes = 0;            // SUM FilespacePageZeroRegionBytes(size_i)   (one retained page-zero image per member)
  std::size_t page_zero_scratch_bytes = 0;    // MAX FilespacePageZeroRegionBytes(size_i)   (one member's page zero is read into it at a time)
  // The bytes the open asks the governed memory for on account of the members (retained + chain): what a ceiling bounds.
  std::uint64_t governed_bytes() const noexcept { return retained_bytes + chain_backing_bytes; }
  bool ok() const noexcept { return error == OpenBudgetError::none; }
};

// `ceiling` 0 = none stated (the governed memory itself is the ceiling, as in the production open); otherwise governed_bytes() above it refuses with
// ceiling_exceeded (its own code, distinct from the memory governor's memory_failure).
// NOTE (P5a-1, SB_OPEN_STAGE_MODEL; owner 2026-12-12): the production open and the live admission pass NO ceiling here. Governed bytes (about 10 MB at
// 4096) are not what the open reserves (its reservations peak at about 140 MB: P5a Finding 1, measured); a P5a round-1 change that passed the page-buffer
// pool limit here was withdrawn. The open's admission is the stage model below, against the native-storage headroom.
inline OpenBudget ComputeOpenBudget(std::span<const OpenBudgetMember> members, std::uint64_t ceiling = 0) noexcept {
  OpenBudget out;
  constexpr std::uint64_t kMax = UINT64_MAX;
  const auto fail = [&](OpenBudgetError e) { out = OpenBudget{}; out.error = e; return out; };
  if (members.empty()) return fail(OpenBudgetError::no_pages);
  for (const auto& m : members) {
    if (!storage::disk::FindCanonicalFilespacePageProfileForSize(m.page_size)) return fail(OpenBudgetError::page_profile_unsupported);
    if (m.pages == 0) return fail(OpenBudgetError::no_pages);
    const std::uint64_t size = m.page_size;
    if (m.pages > kMax / 8 / size) return fail(OpenBudgetError::overflow);                  // 8 * pages * size
    const std::uint64_t image = 8 * m.pages * size;
    if (m.pages > (kMax - 0) / 1024) return fail(OpenBudgetError::overflow);                // 1024 * pages
    const std::uint64_t chain = 1024 * m.pages;
    const std::uint64_t retained = static_cast<std::uint64_t>(storage::database::NativeHostedSourceBackingBytes(m.page_size)) + 256ull * m.pages;
    const std::size_t region = storage::disk::FilespacePageZeroRegionBytes(m.page_size);
    if (image > kMax - out.image_bytes || chain > kMax - out.chain_backing_bytes || retained > kMax - out.retained_bytes ||
        m.pages > kMax - out.all_pages || region > SIZE_MAX - out.page_zero_bytes)
      return fail(OpenBudgetError::overflow);
    out.image_bytes += image;
    out.chain_backing_bytes += chain;
    out.retained_bytes += retained;
    out.all_pages += m.pages;
    out.page_zero_bytes += region;
    out.page_zero_scratch_bytes = std::max(out.page_zero_scratch_bytes, region);
    ++out.members;
  }
  if (out.retained_bytes > kMax - out.chain_backing_bytes) return fail(OpenBudgetError::overflow);
  if (ceiling != 0 && out.governed_bytes() > ceiling) {
    const auto bytes = out.governed_bytes();
    out = OpenBudget{};
    out.error = OpenBudgetError::ceiling_exceeded;
    out.retained_bytes = bytes;  // the offending total, for the diagnostic
  }
  return out;
}

// SEARCH_KEY: SB_OPEN_STAGE_MODEL (filespace catalog P5a-1; owner 2026-12-12, Finding 1 = "check twice", Q-M2' = 1). The PEAK of the native-storage
// (page_buffer) reservations the production open holds at once, stage by stage, as exact arithmetic over the byte figures each reservation takes. The
// figures are computed by the open from its limits with the SAME functions the runtime reserves with (native_database_loop.cpp OpenStageInputsFor); this
// function only knows which reservations are held together. Kind database_crypto (core_runtime, 2 MiB) is not page_buffer and is not counted.
// Held sets, in the order the open takes them (measured 2026-12-12 by a reservation trace at all six page sizes; tests/structure_proof/fs_open_budget.cpp holds the recorded figures):
//   runtime_open       owner + 2 x source (the transient adoption source and the retained reader) + credential + authorization (built-in tier)
//   credential_tier    owner + source + stream + MAX(credential + authorization, measured_credential + measured_authorization) (the measuring stream is
//                      held while the old tier is released and the grown one acquired; the transient source was released)
//   base               owner + source + measured_credential + measured_authorization (held from here to the end of the open)
//   catalog_read       base + capture + scan       (scan = the cohort read's workspace + the catalog fixed-root backing, at the open's catalog scale)
//   catalog_metadata   base + capture + metadata   (the metadata and policy arrays: one at a time, each bounded by the capture's row bound)
//   open_verification  base + capture + verification
//   filespace_members  base + members              (the loop step's ReadFilespaceMembers: the largest supplied member's chain backing + arena slack)
//   resource_artifacts base + capture + verification + resources   (SB_NATIVE_RESOURCE_ARTIFACTS, 2026-12-15: the open verification's resource stage
//                      reserves one page, the retained contents and three times the largest artifact body while the verification workspace is held;
//                      DATA-DEPENDENT (from the artifact rows). OLD (2026-12-15): C1 fed 0. NEW (owner ruling D, 2026-12-16;
//                      SB_PAGE_ZERO_RESOURCE_RESERVATION): C1 feeds one page plus page zero's figure (KiB, rounded down: a lower bound), which the
//                      open reads before the catalog; the verification refuses a file whose figure disagrees with its rows)
// The credential tier, the catalog scale and the capture are DATA-DEPENDENT (sized from the file). C1 (this part) feeds the built-in tier, scale 1 and
// the smallest exact capture, BEFORE the open reserves anything: a LOWER bound of the real peak, so it never refuses an open that would serve (owner-
// approved interim; C2, with the measured tier, before the grown tier is reserved, is P5a-2). Fed the measured tier, the final scale and the capture as
// reserved, it equals the real peak (proof_r3_open_ceiling, in situ: a limit at the peak serves, one byte under does not).
inline constexpr std::uint64_t kNativeStorageArenaSlackBytes = 64 * 1024;  // the slack a governed arena grant carries over its block (one place)

enum class OpenStage : std::uint8_t {
  none, runtime_open, credential_tier, catalog_read, catalog_metadata, open_verification, filespace_members, resource_artifacts
};
constexpr const char* OpenStageName(OpenStage s) noexcept {
  switch (s) {
    case OpenStage::runtime_open: return "runtime_open";
    case OpenStage::credential_tier: return "credential_tier";
    case OpenStage::catalog_read: return "catalog_read";
    case OpenStage::catalog_metadata: return "catalog_metadata";
    case OpenStage::open_verification: return "open_verification";
    case OpenStage::filespace_members: return "filespace_members";
    case OpenStage::resource_artifacts: return "resource_artifacts";
    case OpenStage::none: break;
  }
  return "none";
}

// One byte figure per reservation (each the exact size the runtime asks the governed memory for).
struct OpenStageInputs {
  std::uint64_t owner = 0;                   // the writer's owner backing
  std::uint64_t source = 0;                  // one fixed-root source backing (the adoption's transient one and the retained reader: the same size)
  std::uint64_t credential = 0;              // the credential workspace at the built-in tier
  std::uint64_t authorization = 0;           // the authorization workspace at the built-in tier
  std::uint64_t stream = 0;                  // the tier-measuring stream's workspace
  std::uint64_t measured_credential = 0;     // the credential workspace after the tier is sized (= credential when the file does not grow it)
  std::uint64_t measured_authorization = 0;  // the authorization workspace after the tier is sized
  std::uint64_t scan = 0;                    // the catalog read's workspace + its fixed-root backing, at the catalog scale
  std::uint64_t capture = 0;                 // the retained catalog capture
  std::uint64_t metadata = 0;                // the largest metadata/policy array
  std::uint64_t verification = 0;            // the open verification's workspace
  std::uint64_t members = 0;                 // the members read's grant
  std::uint64_t resources = 0;               // SB_NATIVE_RESOURCE_ARTIFACTS: the resource stage's reservation (C1: page + page zero's figure)
};

struct OpenStagePeak {
  OpenBudgetError error = OpenBudgetError::none;  // none or overflow
  std::uint64_t peak = 0;                         // the largest held set
  OpenStage stage = OpenStage::none;              // the stage that holds it (the first, on a tie)
  bool ok() const noexcept { return error == OpenBudgetError::none; }
};

inline OpenStagePeak ComputeOpenStagePeak(const OpenStageInputs& in) noexcept {
  OpenStagePeak out;
  bool overflow = false;
  const auto add = [&overflow](std::uint64_t a, std::uint64_t b) noexcept -> std::uint64_t {
    if (a > UINT64_MAX - b) { overflow = true; return 0; }
    return a + b;
  };
  const auto consider = [&out](OpenStage stage, std::uint64_t held) noexcept {
    if (held > out.peak) { out.peak = held; out.stage = stage; }
  };
  const std::uint64_t built_in = add(in.credential, in.authorization);
  const std::uint64_t measured = add(in.measured_credential, in.measured_authorization);
  const std::uint64_t base = add(add(in.owner, in.source), measured);
  consider(OpenStage::runtime_open, add(add(add(in.owner, in.source), in.source), built_in));
  consider(OpenStage::credential_tier, add(add(add(in.owner, in.source), in.stream), std::max(built_in, measured)));
  consider(OpenStage::catalog_read, add(add(base, in.capture), in.scan));
  consider(OpenStage::catalog_metadata, add(add(base, in.capture), in.metadata));
  consider(OpenStage::open_verification, add(add(base, in.capture), in.verification));
  consider(OpenStage::filespace_members, add(base, in.members));
  consider(OpenStage::resource_artifacts, add(add(add(base, in.capture), in.verification), in.resources));
  if (overflow) return OpenStagePeak{OpenBudgetError::overflow, 0, OpenStage::none};
  return out;
}

// The hosted credential tier's and the scan tier's catalog limits for a cohort, in one place so the open and the proof read the same numbers.
// `primary` = the member that holds the catalog and credential relations (members.front(); the bootstrap closure stays in the active primary).
// The workspace profile is the PRIMARY's, never the largest of the cohort; the page-zero bytes are the per-member sums of the budget.
inline storage::database::NativeCatalogRelationMemoryLimits OpenCredentialCatalogLimits(const OpenBudgetMember& primary, const OpenBudget& budget) noexcept {
  namespace db = storage::database;
  const auto* profile = storage::disk::FindCanonicalFilespacePageProfileForSize(primary.page_size);
  constexpr auto rows = db::kNativeHostedCatalogRelationMaximumRows;
  db::NativeCatalogRelationMemoryLimits l{profile->uuid, budget.members, db::NativeHostedCatalogBasePages(primary.page_size), rows, rows,
                                          db::NativeHostedCatalogNavigationLimits(primary.page_size)};
  l.navigation.page_zero_bytes = budget.page_zero_scratch_bytes;
  l.page_zero_bytes = budget.page_zero_bytes;
  l.page_zero_scratch_bytes = budget.page_zero_scratch_bytes;
  return l;
}
inline storage::database::NativeCatalogRelationMemoryLimits OpenScanCatalogLimits(const OpenBudgetMember& primary, const OpenBudget& budget,
                                                                                  std::uint32_t scale) noexcept {
  namespace db = storage::database;
  const auto* profile = storage::disk::FindCanonicalFilespacePageProfileForSize(primary.page_size);
  const std::size_t ps = primary.page_size, sc = scale;
  const std::size_t scan_rows = db::kNativeCatalogScanRelationMaximumRows * sc;
  db::NativeCatalogRelationMemoryLimits l{profile->uuid, budget.members,
                                          db::NativeCatalogBasePagesFor(ps, db::kNativeCatalogScanRelationMaximumBytes * sc), scan_rows, scan_rows,
                                          db::NativeCatalogNavigationLimitsFor(ps, scan_rows), db::NativeNameTreeNavigationLimits(ps, scan_rows)};
  l.navigation.page_zero_bytes = budget.page_zero_scratch_bytes;
  if (l.name_trees.maximum_pages) l.name_trees.page_zero_bytes = budget.page_zero_scratch_bytes;
  l.page_zero_bytes = budget.page_zero_bytes;
  l.page_zero_scratch_bytes = budget.page_zero_scratch_bytes;
  return l;
}

// SEARCH_KEY: SB_FILESPACE_LIVE_ADMISSION (filespace catalog P4b). The catalog limits of a serving cohort GROWN by one live-admitted member: the same
// relation workspaces (rows, base pages, navigation shape: they follow the primary, which holds the relations, and the open's scale), with the per-member
// page-zero sums of the grown cohort's budget (`grown` = ComputeOpenBudget over the root, every supplied member and the new one). One function for the
// credential tier and the scan tier, so the open and the admission cannot disagree. The page-zero scratch never shrinks.
inline storage::database::NativeCatalogRelationMemoryLimits GrowCatalogLimitsForMember(storage::database::NativeCatalogRelationMemoryLimits l,
                                                                                       const OpenBudget& grown) noexcept {
  l.maximum_devices = grown.members;
  l.page_zero_bytes = grown.page_zero_bytes;
  l.page_zero_scratch_bytes = std::max(l.page_zero_scratch_bytes, grown.page_zero_scratch_bytes);
  l.navigation.page_zero_bytes = std::max(l.navigation.page_zero_bytes, l.page_zero_scratch_bytes);
  if (l.name_trees.maximum_pages) l.name_trees.page_zero_bytes = std::max(l.name_trees.page_zero_bytes, l.page_zero_scratch_bytes);
  return l;
}

}  // namespace scratchbird::server
