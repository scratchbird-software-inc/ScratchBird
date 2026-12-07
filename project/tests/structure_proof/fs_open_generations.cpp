// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// SEARCH_KEY: SB_FS_OPEN_GENERATIONS_TEST (filespace catalog step 1; owner 2026-12-07). The pure comparison of the open's pre-adoption plan with the adoption:
// a change of EACH recorded generation is found, named, and carries both values; equal generations are no change; the directory digest sees every field of every
// slot and nothing but the content (not the order of the slots). The end-to-end refusal (a real open, a slot edited between plan and adoption) is
// proof_r3_open_members G.1 at all six sizes.
#include "native_open_plan_generations.hpp"
#include <cstdio>
#include <string>

namespace {
namespace srv = scratchbird::server;
namespace pg = scratchbird::storage::page;
using scratchbird::core::platform::Uuid;
int failures = 0;
void Check(bool ok, const std::string& what) { if (!ok) { std::printf("FAIL %s\n", what.c_str()); ++failures; } }
Uuid Id(unsigned n) { Uuid u; u.bytes[0] = 0x01; u.bytes[6] = 0x70; u.bytes[8] = 0x80; u.bytes[15] = static_cast<unsigned char>(n); u.bytes[14] = 0x55; return u; }
pg::NativeFilespaceDirectoryRecord Slot(unsigned n) {
  pg::NativeFilespaceDirectoryRecord r;
  r.bootstrap.filespace_uuid = Id(n); r.bootstrap.page_size_profile_uuid = Id(100 + n); r.bootstrap.page_size_bytes = 8192; r.bootstrap.filespace_role = 5;
  r.bootstrap.lifecycle_state = 1; r.bootstrap.flags = 0; r.locator_uuid = Id(40 + n); r.page_zero_uuid = Id(50 + n); r.page_zero_generation = 1; r.root_set_generation = 1;
  r.total_pages = 100; r.verification_epoch = 0; r.creation_request_uuid = Id(60 + n); r.shadow_of_uuid = {}; r.mirror_state = 0; r.shadow_failure_flags = 0;
  r.physical_filespace_id = n; r.state_generation = 1;
  return r;
}
}  // namespace

int main() {
  using F = srv::OpenGenerationField;
  srv::NativeOpenPlanGenerations base;
  base.page_zero_generation = 3; base.root_set_generation = 4; base.catalog_root_page = 9; base.catalog_root_generation = 5; base.directory_generation = 6;
  base.directory_digest = 0x1234; base.next_local_transaction = 77; base.next_commit_sequence = 78;
  Check(!srv::CompareOpenPlanGenerations(base, base).changed(), "equal generations are no change");
  struct Case { F field; void (*apply)(srv::NativeOpenPlanGenerations&); std::uint64_t planned, adopted; };
  const Case cases[] = {
      {F::page_zero_generation, [](auto& g) { g.page_zero_generation += 1; }, 3, 4},
      {F::root_set_generation, [](auto& g) { g.root_set_generation += 1; }, 4, 5},
      {F::catalog_root_generation, [](auto& g) { g.catalog_root_generation += 1; }, 5, 6},
      {F::directory_generation, [](auto& g) { g.directory_generation += 1; }, 6, 7},
      {F::directory_digest, [](auto& g) { g.directory_digest ^= 1; }, 0x1234, 0x1235},
      {F::next_local_transaction, [](auto& g) { g.next_local_transaction += 1; }, 77, 78},
      {F::next_commit_sequence, [](auto& g) { g.next_commit_sequence += 1; }, 78, 79}};
  std::string names;
  for (const auto& c : cases) {
    auto changed = base;
    c.apply(changed);
    const auto m = srv::CompareOpenPlanGenerations(base, changed);
    Check(m.changed() && m.field == c.field && m.planned == c.planned && m.adopted == c.adopted, std::string("a change of ") + srv::OpenGenerationFieldName(c.field) + " is named with both values");
    Check(names.find(srv::OpenGenerationFieldName(c.field)) == std::string::npos, "each field has its own name");
    names += std::string(srv::OpenGenerationFieldName(c.field)) + ";";
  }
  // the catalog root PAGE number is the key for finding the generation, not a generation: a different page number alone is not a change
  { auto g = base; g.catalog_root_page = 10; Check(!srv::CompareOpenPlanGenerations(base, g).changed(), "the catalog root page number is a locator, not a compared generation"); }
  // more than one change: the first in the fixed order is reported
  { auto g = base; g.next_commit_sequence += 1; g.root_set_generation += 1; const auto m = srv::CompareOpenPlanGenerations(base, g); Check(m.field == F::root_set_generation, "the first changed generation in the fixed order is the one reported"); }
  Check(std::string(srv::kOpenPlanGenerationChangedCode) == "DATABASE.OPEN_FILESPACE_PLAN_GENERATION_CHANGED", "the refusal's code");

  // the directory digest: content only
  const pg::NativeFilespaceDirectoryRecord a[2] = {Slot(1), Slot(2)};
  const pg::NativeFilespaceDirectoryRecord reversed[2] = {Slot(2), Slot(1)};
  const auto d0 = srv::DirectoryRecordsDigest(a);
  Check(d0 == srv::DirectoryRecordsDigest(reversed), "the digest does not depend on the order of the slots");
  Check(d0 != srv::DirectoryRecordsDigest(std::span<const pg::NativeFilespaceDirectoryRecord>(a, 1)), "a missing slot changes the digest");
  using R = pg::NativeFilespaceDirectoryRecord;
  const std::pair<const char*, void (*)(R&)> edits[] = {
      {"filespace_uuid", [](R& r) { r.bootstrap.filespace_uuid = Id(99); }},
      {"profile", [](R& r) { r.bootstrap.page_size_profile_uuid = Id(98); }},
      {"page_size", [](R& r) { r.bootstrap.page_size_bytes = 4096; }},
      {"role", [](R& r) { r.bootstrap.filespace_role = 6; }},
      {"state", [](R& r) { r.bootstrap.lifecycle_state = 2; }},
      {"flags", [](R& r) { r.bootstrap.flags = 1; }},
      {"locator", [](R& r) { r.locator_uuid = Id(97); }},
      {"page_zero_uuid", [](R& r) { r.page_zero_uuid = Id(96); }},
      {"page_zero_generation", [](R& r) { r.page_zero_generation = 2; }},
      {"root_set_generation", [](R& r) { r.root_set_generation = 2; }},
      {"total_pages", [](R& r) { r.total_pages = 101; }},
      {"verification_epoch", [](R& r) { r.verification_epoch = 1; }},
      {"creation_request", [](R& r) { r.creation_request_uuid = Id(95); }},
      {"shadow_of", [](R& r) { r.shadow_of_uuid = Id(94); }},
      {"mirror_state", [](R& r) { r.mirror_state = 1; }},
      {"shadow_failure_flags", [](R& r) { r.shadow_failure_flags = 1; }},
      {"physical_filespace_id", [](R& r) { r.physical_filespace_id = 7; }},
      {"state_generation", [](R& r) { r.state_generation = 2; }}};
  for (const auto& [name, edit] : edits) {
    pg::NativeFilespaceDirectoryRecord edited[2] = {Slot(1), Slot(2)};
    edit(edited[1]);
    Check(srv::DirectoryRecordsDigest(edited) != d0, std::string("the digest sees a change of the slot field ") + name);
  }
  if (failures) { std::printf("FS_OPEN_GENERATIONS RED failures=%d\n", failures); return 1; }
  std::printf("FS_OPEN_GENERATIONS GREEN\n");
  return 0;
}
