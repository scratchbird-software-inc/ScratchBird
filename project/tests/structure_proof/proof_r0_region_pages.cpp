// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_REGION_PAGES (owner 2026-12-01; SB_CLARIFY_PAGE_ZERO_REGION_ALLOCATION_RECORD).
//
// The page-zero REGION is ceil(7040 / S) pages: 2 at 4096, 1 at 8192 and above. This proof (registered at every size by
// sb_add_structure_proof, meaningful at 4096 where page 1 belongs to the region) shows that every reader that walks allocated
// pages handles the region's extra page:
//   RG.1 geometry: the region page count, the common header at byte 4096 and the root directory inside the region.
//   RG.2 roots: no root of the filespace names a region page; every root page is allocated.
//   RG.3 allocation-map walk (production ReadNativeAllocationChainFromOpenDevice): every region page has an allocated slot and
//        record owned by the filespace with the page-zero role type; the record page UUIDs are distinct; the allocated popcount
//        equals the number of allocated records and total_pages - allocated equals page zero's free_pages.
//   RG.4 no typed-page reader meets the region page: the production open verification and Restart in a new process (the serving
//        open) reach SERVING, and the open discovery and the serving open leave the file byte-identical.
// The allocation record and page type of the region's extra page are TENTATIVE (the spec leaves them undecided).

#include "native_proof_fixture.hpp"

#include "filespace_bootstrap.hpp"
#include "allocation_map_inplace_page.hpp"
#include "native_allocation_map.hpp"
#include "native_database_open_discovery.hpp"

#include <cstdio>
#include <set>
#include <string>

namespace {
namespace st = scratchbird::tests;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;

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
  const std::uint32_t page_size = st::ProofPageSizeFromArguments(argc, argv);
  const std::string serving_bin = st::ProofServingBinFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(page_size)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} [--serving-bin PATH]\n");
    return 2;
  }
  std::printf("PROOF r0_region_pages page_size=%u%s\n", page_size, page_size == 4096 ? " (tentative size)" : "");
  st::NativeProofFixture fixture(page_size, "r0_region_pages");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("RG.0 FAIL create refused: code=%s detail=%s\n", created.code.c_str(), created.detail.c_str());
    std::printf("PROOF_RED page_size=%u cause=%s:%s\n", page_size, created.code.c_str(), created.detail.c_str());
    return 1;
  }
  const auto digest = fixture.DatabaseDigest();
  const auto opened = fixture.Open();
  if (!opened.ok) {
    std::printf("RG.0 FAIL open refused: code=%s detail=%s\n", opened.code.c_str(), opened.detail.c_str());
    std::printf("PROOF_RED page_size=%u\n", page_size);
    return 1;
  }
  const auto& zero = *opened.page_zero;
  const std::uint64_t region = d::FilespacePageZeroRegionPages(page_size);

  {  // RG.1 geometry
    st::ProofFinding f;
    f.Require(region == (page_size == 4096 ? 2u : 1u), "region pages is 2 at 4096 and 1 above, got " + std::to_string(region));
    f.Require(d::FilespacePageZeroRegionBytes(page_size) == region * page_size, "region bytes is whole pages");
    f.Require(zero.total_pages > region, "the file is larger than the region");
    Report("RG.1 region geometry", f);
  }
  {  // RG.2 roots
    st::ProofFinding f;
    for (const auto& root : zero.roots)
      f.Require(root.page_number >= region, "root kind " + std::to_string(root.kind) + " page " + std::to_string(root.page_number) +
                                                " is not inside the page-zero region (first allocatable page " + std::to_string(region) + ")");
    Report("RG.2 no root names a region page", f);
  }
  {  // RG.3 allocation-map walk
    st::ProofFinding f;
    d::FileDevice device;
    const auto open = device.Open(fixture.database_path().string(), d::FileOpenMode::open_existing_read_only,
                                  d::DatabaseFileOwnership::native_data_file);
    f.Require(open.ok(), "the proof opens the database read-only for the allocation walk");
    if (open.ok()) {
      const d::FilespaceBootstrapBinding binding{zero.bootstrap.database_uuid, zero.bootstrap.filespace_uuid,
                                                 zero.bootstrap.page_size_profile_uuid};
      const auto chain = pg::ReadNativeAllocationChainFromOpenDevice(device, binding, 64ull << 20);
      f.Require(chain.ok(), "the production allocation chain read accepts the file (error " + std::to_string(static_cast<int>(chain.error)) + ")");
      if (chain.ok()) {
        std::uint64_t records = 0, total_slots = 0;
        std::set<std::array<unsigned char, 16>> region_uuids;
        for (const auto& page : chain.pages) {
          const auto& map = *page.map;
          total_slots += map.states.size();
          records += map.records.size();
          for (const auto& record : map.records)
            if (record.page_number < region) {
              f.Require(record.owner_uuid == zero.bootstrap.filespace_uuid, "region page " + std::to_string(record.page_number) + " is owned by the filespace");
              f.Require(record.page_type == (zero.bootstrap.filespace_role <= 4 ? 1u : 2u),
                        "region page " + std::to_string(record.page_number) + " carries the page-zero role type");
              f.Require(region_uuids.insert(record.page_uuid.bytes).second, "region page " + std::to_string(record.page_number) + " has its own page UUID");
            }
        }
        f.Require(region_uuids.size() == region, "every region page has an allocation record (found " + std::to_string(region_uuids.size()) + ")");
        // OLD (until map format v2, growth S2): total_slots == total_pages (the last map was short). NEW (owner Q2 = map format v2, 2026-12-02): every
        // map has full coverage C, so the slots cover every page of the file PLUS the beyond-extent slots of the last map; the popcount below
        // counts only slots inside page zero's total, so the allocated/free arithmetic is unchanged.
        {
          const std::uint64_t coverage = pg::AllocationMapInplaceSlotsPerPage(page_size);
          f.Require(total_slots == chain.pages.size() * coverage && total_slots >= zero.total_pages && total_slots - zero.total_pages < coverage,
                    "the map slots cover every page of the file (full-coverage maps: " + std::to_string(total_slots) + " slots, " + std::to_string(total_slots - zero.total_pages) + " beyond extent)");
          std::uint64_t counted = 0;
          for (const auto n : chain.state_counts) counted += n;
          f.Require(counted == zero.total_pages, "the state counts add up to page zero's total_pages: beyond-extent slots are not counted");
        }
        const auto allocated = chain.state_counts[2];
        f.Require(allocated == records, "the allocated popcount (" + std::to_string(allocated) + ") equals the allocated record count (" + std::to_string(records) + ")");
        f.Require(zero.total_pages - allocated >= zero.free_pages && chain.state_counts[0] == zero.free_pages,
                  "free slots (" + std::to_string(chain.state_counts[0]) + ") equal page zero's free_pages (" + std::to_string(zero.free_pages) + ")");
        f.Note("allocated=" + std::to_string(allocated) + " free=" + std::to_string(chain.state_counts[0]) + " map_pages=" + std::to_string(chain.pages.size()));
      }
      (void)device.Close();
    }
    Report("RG.3 allocation-map walk and popcount", f);
  }
  {  // RG.4 typed-page readers via the serving open
    st::ProofFinding f;
    f.Require(fixture.DatabaseDigest() == digest, "the open discovery and the allocation walk left the file byte-identical");
    if (serving_bin.empty()) {
      f.Require(false, "no --serving-bin / SB_PROOF_SERVING_BIN: the serving open could not be run");
    } else {
      const auto served = fixture.ServeInNewProcess(serving_bin);
      f.Require(served.exit_status == 0 && served.first_line.rfind("SERVING state=serving ", 0) == 0,
                "the open verification and Restart reach SERVING with exit 0: status=" + std::to_string(served.exit_status) + " " + served.first_line);
      f.Require(fixture.DatabaseDigest() == digest, "the serving open left the file byte-identical");
    }
    Report("RG.4 serving open handles the region page", f);
  }
  std::printf("PROOF_%s page_size=%u failures=%d\n", failures == 0 ? "GREEN" : "RED", page_size, failures);
  if (failures != 0) std::printf("FIRST_FAILING_LINE %s\n", first_failure.c_str());
  return failures == 0 ? 0 : 1;
}
