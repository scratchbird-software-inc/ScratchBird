// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH (owner 2026-12-02).
//
// File growth at one page size S (registered at every size by sb_add_structure_proof). Owner design: growth is controlled by the file
// management agent; the page management agent asks for room when free pages run low; the default increment is about 10 MB (a page
// count that depends on the page size). The steps:
//   G.1 create a small database at S (production create) and record its file size, total_pages, free_pages and allocation map count.
//   G.2 GROW it through the production growth path: the file is extended, page zero's total_pages and free_pages are rewritten under
//       MGA's rules, and new allocation-map pages are appended past the create-time maps when the new pages exceed their coverage.
//   G.3 reopen: the open discovery and the serving open accept the grown file; every page allocated before the growth survives byte
//       for byte (the allocation records and the page images).
//   G.4 the new pages are allocatable: the production page allocator hands out pages from the new range.
//   G.5 only the database file exists beside the fixture directory entry (single file).
//   G.6 at 4096, where the create-time maps cap the file, growth past that cap appends new map pages (the first appended map page is
//       linked from the last create-time map page).
//
// STATE TODAY (survey, see growth-definition.md): there is NO native growth entry point. The page-zero growth BODY writer exists
// (WriteFilespacePageZeroGrowthBodyFromOpenDevice, filespace_page_zero.cpp:506, exercised only by native_page_zero_growth_body_gate), the
// legacy header-based ExtendPhysicalFilespaceCapacity (filespace_header.cpp, used by filespace_growth.cpp:1589 and the legacy-shaped
// EngineFilespacePreallocate) does not act on a native database, and the allocation-map writer states that maps are not extended
// (allocation_map_writer.hpp:37, "filespace growth comes later"). This proof therefore FAILS RED at G.2 and never skips; G.3-G.6 are
// reported as not reached. Its assertions must not be changed to let it pass: build the growth path.

#include "native_proof_fixture.hpp"

#include "filespace_bootstrap.hpp"

#include <cstdio>
#include <string>

namespace {
namespace st = scratchbird::tests;
namespace d = scratchbird::storage::disk;

int failures = 0;
std::string first_failure;
void Report(const std::string& rung, const st::ProofFinding& finding) {
  for (const auto& note : finding.notes) std::printf("  note %s: %s\n", rung.c_str(), note.c_str());
  if (finding.ok) {
    std::printf("%s PASS\n", rung.c_str());
    return;
  }
  for (const auto& failure : finding.failures) {
    std::printf("%s FAIL %s\n", rung.c_str(), failure.c_str());
    if (first_failure.empty()) first_failure = rung + " " + failure;
    ++failures;
  }
}
}  // namespace

int main(int argc, char** argv) {
  const std::uint32_t size = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(size)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth page_size=%u%s\n", size, size == 4096 ? " (tentative size)" : "");
  st::NativeProofFixture fixture(size, "r0_growth");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("G.1 FAIL create refused: %s %s\n", created.code.c_str(), created.detail.c_str());
    std::printf("PROOF_RED page_size=%u\n", size);
    return 1;
  }
  const auto opened = fixture.Open();
  {
    st::ProofFinding f;
    f.Require(opened.ok, "the created file opens: " + opened.code + " " + opened.detail);
    if (opened.ok) {
      f.Note("create-time total_pages=" + std::to_string(opened.page_zero->total_pages) + " free_pages=" + std::to_string(opened.page_zero->free_pages) +
             " file_bytes=" + std::to_string(opened.page_zero->total_pages * size));
    }
    Report("G.1 create small and record the state", f);
  }
  {
    st::ProofFinding f;
    f.Require(false,
              "no production growth path for a native database exists: the page-zero growth body writer is not called by any growth "
              "operation, the allocation-map writer does not extend maps (allocation_map_writer.hpp:37) and the legacy "
              "ExtendPhysicalFilespaceCapacity acts on a legacy header; see growth-definition.md");
    Report("G.2 grow through the production growth path", f);
  }
  for (const char* step : {"G.3 reopen and old pages survive", "G.4 new pages allocatable", "G.5 single file", "G.6 map pages appended past the create-time cap"})
    std::printf("%s NOT REACHED (G.2 failed)\n", step);
  std::printf("PROOF_%s page_size=%u failures=%d\n", failures == 0 ? "GREEN" : "RED", size, failures);
  if (failures) std::printf("FIRST_FAILING_LINE %s\n", first_failure.c_str());
  return failures == 0 ? 0 : 1;
}
