// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_FILESPACE_OPEN_PLAN_GENERATIONS (filespace catalog step 1; owner 2026-12-07: ADD a recorded generation check).
//
// The multi-device open reads the directory and the filespace catalog rows from the ROOT before adoption (the stage-1 plan), then adopts the cohort. The
// final verification classifies the adopted union again, but until now nothing compared the plan with what the adoption actually read: a root changed
// between the two (a directory slot edit, a committed catalog transaction, a page-zero move) opened with a plan built from the old bytes.
// NEW: the plan RECORDS the generations it was built from (this struct); after the adoption's own catalog capture the same generations are taken from
// the capture and compared. Any difference refuses the open with its OWN code (DATABASE.OPEN_FILESPACE_PLAN_GENERATION_CHANGED) carrying the field name and
// BOTH values as typed u64 fields. Pure functions: the unit proof (fs_open_generations) calls them without an engine.
#include "storage/database/native_catalog_cohort_capture.hpp"
#include "storage/page/native_filespace_directory.hpp"
#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace scratchbird::server {

struct NativeOpenPlanGenerations {
  std::uint64_t page_zero_generation = 0;      // the root's page zero generation
  std::uint64_t root_set_generation = 0;       // the root set generation in page zero
  std::uint64_t catalog_root_page = 0;         // which page is the catalog root (root kind 2) the generation below belongs to
  std::uint64_t catalog_root_generation = 0;   // that page's generation: the catalog snapshot the plan's rows were read from
  std::uint64_t directory_generation = 0;      // the first directory page's generation
  std::uint64_t directory_digest = 0;          // a digest of every directory record (every slot's every field the open reads)
  std::uint64_t next_local_transaction = 0;    // the TIP counters: a committed or begun transaction moves them
  std::uint64_t next_commit_sequence = 0;
};

enum class OpenGenerationField : std::uint8_t {
  none,
  page_zero_generation,
  root_set_generation,
  catalog_root_generation,
  directory_generation,
  directory_digest,
  next_local_transaction,
  next_commit_sequence
};
constexpr const char* OpenGenerationFieldName(OpenGenerationField f) noexcept {
  switch (f) {
    case OpenGenerationField::page_zero_generation: return "page_zero_generation";
    case OpenGenerationField::root_set_generation: return "root_set_generation";
    case OpenGenerationField::catalog_root_generation: return "catalog_root_generation";
    case OpenGenerationField::directory_generation: return "directory_generation";
    case OpenGenerationField::directory_digest: return "directory_digest";
    case OpenGenerationField::next_local_transaction: return "next_local_transaction";
    case OpenGenerationField::next_commit_sequence: return "next_commit_sequence";
    case OpenGenerationField::none: break;
  }
  return "none";
}
// The one code of this refusal (a registry of its own: this file); the fields are the name of the generation and both values.
inline constexpr const char* kOpenPlanGenerationChangedCode = "DATABASE.OPEN_FILESPACE_PLAN_GENERATION_CHANGED";

struct OpenGenerationMismatch {
  OpenGenerationField field = OpenGenerationField::none;
  std::uint64_t planned = 0, adopted = 0;
  bool changed() const noexcept { return field != OpenGenerationField::none; }
};

// FNV-1a 64 over every field of every record the open reads, records in filespace-UUID order (the order the slots happen to have is not part of it).
inline std::uint64_t DirectoryRecordsDigest(std::span<const storage::page::NativeFilespaceDirectoryRecord> records) noexcept {
  std::vector<const storage::page::NativeFilespaceDirectoryRecord*> sorted;
  sorted.reserve(records.size());
  for (const auto& r : records) sorted.push_back(&r);
  std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) { return a->bootstrap.filespace_uuid < b->bootstrap.filespace_uuid; });
  std::uint64_t h = 14695981039346656037ULL;
  const auto byte = [&](std::uint8_t b) { h ^= b; h *= 1099511628211ULL; };
  const auto u64 = [&](std::uint64_t v) { for (unsigned i = 0; i < 8; ++i) byte(static_cast<std::uint8_t>(v >> (8 * i))); };
  const auto id = [&](const core::platform::Uuid& v) { for (const auto b : v.bytes) byte(b); };
  u64(sorted.size());
  for (const auto* r : sorted) {
    id(r->bootstrap.filespace_uuid); id(r->bootstrap.page_size_profile_uuid);
    u64(r->bootstrap.page_size_bytes); u64(r->bootstrap.filespace_role); u64(r->bootstrap.lifecycle_state); u64(r->bootstrap.flags);
    id(r->locator_uuid); id(r->page_zero_uuid);
    u64(r->page_zero_generation); u64(r->root_set_generation); u64(r->total_pages); u64(r->verification_epoch);
    id(r->creation_request_uuid); id(r->shadow_of_uuid);
    u64(r->mirror_state); u64(r->shadow_failure_flags); u64(r->physical_filespace_id); u64(r->state_generation);
  }
  return h;
}

// The generations the adoption's own catalog capture read, in the same shape as the plan's. `capture` must be ok(). The catalog root's generation is found
// among the captured physical pages by its page number (0 when the capture did not list it, which then differs from any planned generation).
inline NativeOpenPlanGenerations OpenGenerationsFromCapture(const storage::database::NativeCatalogCapture& capture, std::uint64_t catalog_root_page,
                                                            const core::platform::Uuid& root_filespace) noexcept {
  NativeOpenPlanGenerations out;
  if (const auto& source = capture.source(); source) {
    out.page_zero_generation = source->source_generation;
    out.root_set_generation = source->root_set_generation;
  }
  out.catalog_root_page = catalog_root_page;
  for (const auto& page : capture.physical_pages())
    if (page.header.filespace_uuid == root_filespace && page.header.page_number == catalog_root_page) { out.catalog_root_generation = page.header.page_generation; break; }
  out.directory_generation = capture.directory_generation();
  out.directory_digest = DirectoryRecordsDigest(capture.filespaces());
  if (const auto inventory = capture.inventory(); inventory) {
    out.next_local_transaction = inventory->inventory.next_local_transaction_id;
    out.next_commit_sequence = inventory->inventory.next_commit_sequence;
  }
  return out;
}

// The first generation that differs, in a fixed order (the order of the fields above); none = the plan is still current.
inline OpenGenerationMismatch CompareOpenPlanGenerations(const NativeOpenPlanGenerations& planned, const NativeOpenPlanGenerations& adopted) noexcept {
  using F = OpenGenerationField;
  const auto check = [&](F f, std::uint64_t a, std::uint64_t b) { return a == b ? OpenGenerationMismatch{} : OpenGenerationMismatch{f, a, b}; };
  for (const auto& m : {check(F::page_zero_generation, planned.page_zero_generation, adopted.page_zero_generation),
                        check(F::root_set_generation, planned.root_set_generation, adopted.root_set_generation),
                        check(F::catalog_root_generation, planned.catalog_root_generation, adopted.catalog_root_generation),
                        check(F::directory_generation, planned.directory_generation, adopted.directory_generation),
                        check(F::directory_digest, planned.directory_digest, adopted.directory_digest),
                        check(F::next_local_transaction, planned.next_local_transaction, adopted.next_local_transaction),
                        check(F::next_commit_sequence, planned.next_commit_sequence, adopted.next_commit_sequence)})
    if (m.changed()) return m;
  return {};
}

}  // namespace scratchbird::server
