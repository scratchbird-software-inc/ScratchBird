// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH (owner 2026-12-02; native file growth S4, owner 2026-12-03).
//
// File growth at one page size S (registered at every size by sb_add_structure_proof). Owner design: growth is controlled by the file management
// agent; the page management agent asks for room when free pages run low; the default increment is about 10 MB (a page count that depends on the
// page size). The steps, now through the PRODUCTION growth operation (NativeFilespaceGrower, on a management thread, through a ManagementPort with its
// own descriptor; NOT the test-only ManualGrow):
//   G.1 create a small database at S (production create) and record its file size, total_pages, free_pages and allocation map count.
//   G.2 GROW it by one provisional increment (GrowthIncrementPagesForBytes: the pages that get as close to 10 MiB as possible without exceeding it):
//       the file is extended (native reservation), page zero's total_pages is rewritten (generation + 1, the one commit), and new allocation-map
//       pages are appended past the create-time maps when the new pages exceed their coverage (counted independently by the raw-byte oracle).
//   G.3 reopen: the open discovery, the production map reader and the serving open (a new process) accept the grown file; every byte that was there
//       before the growth survives (the allocation records and the page images) except page zero's 384-byte body and, when a map was appended, the
//       one 512-byte link unit of the last old map.
//   G.4 the new pages are allocatable: the production page allocator, through the in-memory index the growth published AND through an index built
//       from the reopened file, hands out pages from the new range (never a map page, never a page beyond the total).
//   G.5 only the database file exists beside the fixture directory entry (single file).
//   G.6 map pages appended past the create-time cap are linked from the last old map (the first appended map is at the first page of its range);
//       where the growth stays inside the last map's coverage no map page is written at all.
//
// HISTORY: this proof was RED at G.2 ("no production growth path") until native growth S4. G.2-G.6 were NOT weakened: only the stub that failed by
// construction was replaced by the real steps.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "native_allocation_map.hpp"

#include <cstdio>
#include <set>
#include <string>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
using gr::u64;
using u32 = std::uint32_t;
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} --serving-bin PATH\n");
    return 2;
  }
  const std::string serving_bin = st::ProofServingBinFromArguments(argc, argv);
  std::printf("PROOF r0_growth page_size=%u%s\n", S, S == 4096 ? " (tentative size)" : "");
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth");
  const u64 T0 = gr::SmallTotal(S);
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("G.1 FAIL create refused: %s %s\n", created.code.c_str(), created.detail.c_str());
    std::printf("PROOF_RED page_size=%u\n", S);
    return 1;
  }
  const auto path = fixture.database_path();
  u64 free0 = 0, maps0 = 0, E0 = 0, last_map_page = 0, root_page = 0;
  gr::Bytes before;  // the whole file before the growth
  {
    st::ProofFinding f;
    const auto opened = fixture.Open();
    f.Require(opened.ok, "G.1 the created file opens: " + opened.code + " " + opened.detail);
    if (opened.ok) {
      f.Require(opened.page_zero->total_pages == T0, "G.1 total_pages is what the create was asked for");
      const auto root = [&] {
        for (const auto& r : opened.page_zero->roots)
          if (r.kind == 3) return r;
        return d::FilespaceRootReference{};
      }();
      root_page = root.page_number;
      const auto o = gr::OracleReadChain(path, S, root.page_number, T0);
      f.Require(o.ok(), "G.1 the oracle accepts the created chain: " + o.error);
      free0 = o.free_live;
      maps0 = o.maps.size();
      E0 = o.covered;
      last_map_page = o.maps.empty() ? 0 : o.maps.back().page;
      f.Note("create-time total_pages=" + std::to_string(T0) + " free_pages=" + std::to_string(opened.page_zero->free_pages) + " (oracle free " +
             std::to_string(free0) + ") maps=" + std::to_string(maps0) + " coverage_end=" + std::to_string(E0) + " file_bytes=" + std::to_string(T0 * S));
      f.Require(gr::FileLength(path) == T0 * S, "G.1 the file is total_pages * page size bytes");
    }
    before.assign(gr::FileLength(path), 0);
    f.Require(gr::PRead(path, 0, before, before.size()), "G.1 the whole file is read for the later byte comparison");
    rep.Report("G.1 create small and record the state", f);
  }
  const u64 n = pg::GrowthIncrementPagesForBytes(S);
  const u64 T1 = T0 + n;
  const u64 expected_maps = gr::OracleMapsToAppend(S, E0, T1);
  pg::GrowthOperationResult grown;
  d::FilespacePageZero zero_before;
  gr::Bytes grown_bytes;
  {
    st::ProofFinding f;
    gr::GrowthRig rig(path);
    f.Require(rig.ok, "G.2 the production rig opens (user device + management port on its own descriptor): " + rig.error);
    if (rig.ok) {
      zero_before = rig.file.zero;
      pg::GrowthOperationRequest request;
      request.request_uuid = rig.ids.Next();
      request.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
      request.mode = pg::GrowthMode::by_pages;
      request.value = n;
      pg::GrowthPolicy policy;  // the provisional defaults: 1 MiB reservation chunks, native reservation required, no limits
      grown = rig.grower->Grow(request, policy);
      f.Require(grown.ok(), std::string("G.2 the production growth operation succeeds: ") + pg::GrowthErrorCode(grown.error));
      f.Require(grown.committed && grown.old_total_pages == T0 && grown.new_total_pages == T1 && grown.pages_added == n && grown.bytes_added == n * S,
                "G.2 the result carries the evidence fields: old/new total, pages and bytes added");
      f.Require(grown.map_pages_added == expected_maps,
                "G.2 map pages added == the independent oracle's count (" + std::to_string(grown.map_pages_added) + " vs " + std::to_string(expected_maps) + ")");
      f.Require(gr::FileLength(path) == T1 * S, "G.2 the file is exactly total_pages * page size after the growth");
      const auto zero = gr::RawPageZero(path, S);
      f.Require(zero && zero->total_pages == T1 && zero->page_generation == zero_before.page_generation + 1 &&
                    zero->root_set_generation == zero_before.root_set_generation + 1,
                "G.2 page zero says total_pages = T1 with page and root-set generations advanced by one (the one commit)");
      const auto o = gr::OracleReadChain(path, S, rig.file.allocation_root.page_number, T1);
      f.Require(o.ok(), "G.2 the oracle accepts the grown chain: " + o.error);
      f.Require(o.ok() && o.free_live == free0 + n - expected_maps, "G.2 free pages grew by the increment minus the appended maps' own pages");
      f.Require(rig.index.total_pages() == T1 && rig.index.free_count() == o.free_live && rig.index.map_count() == maps0 + expected_maps,
                "G.2 the in-memory index was published and equals the oracle");
      f.Note("grew " + std::to_string(n) + " pages (" + std::to_string(n * S) + " bytes, " + std::to_string(grown.extend_chunks) + " reservation chunk(s), " +
             std::to_string(grown.syncs) + " syncs): total " + std::to_string(T0) + " -> " + std::to_string(T1) + ", " + std::to_string(expected_maps) + " map page(s) appended");
    }
    rig.Close();
    grown_bytes.assign(gr::FileLength(path), 0);
    f.Require(gr::PRead(path, 0, grown_bytes, grown_bytes.size()), "G.2 the grown file is read");
    rep.Report("G.2 grow through the production growth path", f);
  }
  {
    st::ProofFinding f;  // G.3 byte-for-byte survival
    if (grown.ok() && grown_bytes.size() == T1 * S && before.size() == T0 * S) {
      u64 outside = 0, first = 0;
      const u64 link_lo = last_map_page * S, link_hi = last_map_page * S + 512;
      for (u64 b = 0; b < before.size(); ++b) {
        if (grown_bytes[b] == before[b]) continue;
        const bool zero_body = b >= d::kFilespacePageZeroGrowthBodyOffset && b < d::kFilespacePageZeroGrowthBodyOffset + d::kFilespacePageZeroGrowthBodyBytes;
        const bool link_unit = expected_maps > 0 && b >= link_lo && b < link_hi;
        if (zero_body || link_unit) continue;
        if (!outside) first = b;
        ++outside;
      }
      f.Require(outside == 0, "G.3 every byte of the pre-growth file survives except page zero's 384-byte body" +
                                  std::string(expected_maps ? " and the last old map's 512-byte link unit" : "") + ": " + std::to_string(outside) + " other bytes differ" +
                                  (outside ? " (first at byte " + std::to_string(first) + ")" : ""));
      // the new range holds only the appended map pages; everything else in it is zero (the tail discard and the reservation guarantee it)
      std::set<u64> map_pages;
      const auto o = gr::OracleReadChain(path, S, root_page, T1);
      for (const auto& m : o.maps)
        if (m.page >= T0) map_pages.insert(m.page);
      u64 nonzero = 0;
      for (u64 page = T0; page < T1; ++page) {
        if (map_pages.count(page)) continue;
        for (u64 b = page * S; b < (page + 1) * S; ++b) nonzero += grown_bytes[b] != 0;
      }
      f.Require(nonzero == 0, "G.3 every new page that is not an appended map page is zero: " + std::to_string(nonzero) + " non-zero bytes");
    } else {
      f.Require(false, "G.3 not reached: G.2 failed");
    }
    rep.Report("G.3a old bytes survive; the new range is zero but for the appended maps", f);
  }
  {
    st::ProofFinding f;  // G.3 reopen
    const auto opened = fixture.Open();
    f.Require(opened.ok, "G.3 the open discovery accepts the grown file: " + opened.code + " " + opened.detail);
    if (opened.ok) f.Require(opened.page_zero->total_pages == T1, "G.3 discovery reads total_pages = T1");
    d::FileDevice device;
    f.Require(device.Open(path.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok(), "G.3 the file opens read-only");
    if (opened.ok && device.is_open()) {
      const auto chain = pg::ReadNativeAllocationChainFromOpenDevice(
          device, {opened.page_zero->bootstrap.database_uuid, opened.page_zero->bootstrap.filespace_uuid, opened.page_zero->bootstrap.page_size_profile_uuid},
          8 * T1 * S);
      f.Require(chain.ok(), "G.3 the production open-path map reader accepts the grown file (error " + std::to_string(static_cast<int>(chain.error)) + ")");
      f.Require(chain.ok() && chain.pages.size() == maps0 + expected_maps, "G.3 the reader walks the old maps and every appended map");
      f.Require(chain.ok() && chain.state_counts[0] == free0 + n - expected_maps, "G.3 the reader's free-state count equals the oracle's");
    }
    if (device.is_open()) (void)device.Close();
    if (!serving_bin.empty()) {
      const auto served = fixture.ServeInNewProcess(serving_bin);
      f.Require(served.exit_status == 0 && served.first_line.rfind("SERVING state=serving ", 0) == 0,
                "G.3 the production serving open (new process: verification, Restart, clean shutdown) accepts the grown file: status=" + std::to_string(served.exit_status) +
                    " " + served.first_line + " | " + served.all_output.substr(0, 400));
    } else {
      f.Require(false, "G.3 no --serving-bin / SB_PROOF_SERVING_BIN: the serving open could not be run");
    }
    rep.Report("G.3 reopen: discovery, the map reader and the serving open accept the grown file", f);
  }
  {
    st::ProofFinding f;  // G.4 allocate from the new range after the reopen (a fresh index built from the file)
    gr::GrowthRig rig(path);
    f.Require(rig.ok, "G.4 reopen the rig: " + rig.error);
    if (rig.ok) {
      auto binding = rig.file.binding;
      binding.index = &rig.index;
      f.Require(rig.index.Build(*rig.file.sink, rig.file.binding) == pg::AllocationWriteError::none && rig.index.total_pages() == T1, "G.4 an index built from the reopened file knows total T1");
      std::set<u64> got;
      u64 first_new = 0;
      for (u64 i = 0; i < rig.index.free_count() && !first_new; ++i) {
        pg::PageAllocationRequest r;
        r.page_type = gr::PickRegisteredPageType();
        r.owner_uuid = rig.ids.Next();
        r.page_uuid = rig.ids.Next();
        r.allocation_uuid = rig.ids.Next();
        const auto a = pg::AllocatePage(*rig.file.sink, binding, r);
        if (!a.ok()) {
          f.Require(false, std::string("G.4 an allocation failed: ") + pg::AllocationWriteErrorName(a.error));
          break;
        }
        f.Require(a.page_number < T1 && got.insert(a.page_number).second, "G.4 allocated pages are inside the new total and distinct");
        if (a.page_number >= T0) first_new = a.page_number;
      }
      f.Require(first_new >= T0 && first_new < T1, "G.4 the production allocator hands out a page from the NEW range [T0, T1): " + std::to_string(first_new));
      const auto o = gr::OracleReadChain(path, S, rig.file.allocation_root.page_number, T1);
      bool is_map = false;
      for (const auto& m : o.maps) is_map = is_map || m.page == first_new;
      f.Require(o.ok() && !is_map, "G.4 it is not an appended map page, and the oracle still accepts the chain");
      f.Require(rig.index.free_count() == o.free_live, "G.4 the index equals the oracle after the allocations");
    }
    rig.Close();
    rep.Report("G.4 the new pages are allocatable", f);
  }
  {
    st::ProofFinding f;  // G.6
    const u64 first_range = E0;  // the first appended map sits at the first page of its range = the old coverage end
    const auto o = gr::OracleReadChain(path, S, root_page, T1);
    f.Require(o.ok(), "G.6 the oracle accepts the final chain: " + o.error);
    if (o.ok()) {
      f.Require(o.maps.size() == maps0 + expected_maps, "G.6 the chain has the old maps plus the appended ones");
      if (expected_maps > 0) {
        f.Require(o.maps[maps0 - 1].next == first_range, "G.6 the last create-time map links to the first appended map (page " + std::to_string(first_range) + ")");
        f.Require(o.maps[maps0].page == first_range && o.maps[maps0].first_page == first_range, "G.6 the first appended map sits at the first page of the range it covers (it covers itself)");
        for (u64 j = 0; j < expected_maps; ++j)
          f.Require(o.maps[maps0 + j].first_page == first_range + j * gr::OracleSlotsPerPage(S) && o.maps[maps0 + j].version == 2, "G.6 appended map " + std::to_string(j) + " is full-coverage version 2 at its range start");
      } else {
        f.Require(o.maps.size() == maps0 && o.covered >= T1 && E0 >= T1, "G.6 the growth stayed inside the last map's coverage: no map page was written");
        f.Note("G.6 at this page size the increment fits in the create-time last map (coverage end " + std::to_string(E0) + " >= " + std::to_string(T1) + ")");
      }
    }
    rep.Report("G.6 map pages appended past the create-time cap", f);
  }
  {
    st::ProofFinding f;  // G.7 a SERVED open of a file with an unaccounted tail (a growth that crashed before its page-zero write left one)
    const u64 declared = T1 * S, tail = 2ull * S + 17;
    {
      gr::OpenFile raw(path, true);
      f.Require(raw.ok, "G.7 open to craft a tail");
      if (raw.ok) {
        f.Require(raw.sink->ExtendTo(declared + tail, d::CarefulExtendReservation::require_native).ok(), "G.7 the tail is reserved (two pages and 17 bytes)");
        std::vector<scratchbird::core::platform::byte> junk(tail, 0xEE);
        f.Require(raw.sink->WriteAt(declared, junk).ok() && raw.sink->Sync().ok(), "G.7 the tail holds junk");
      }
    }
    if (!serving_bin.empty()) {
      const auto served = fixture.ServeInNewProcess(serving_bin);
      f.Require(served.exit_status == 0 && served.first_line.rfind("SERVING state=serving ", 0) == 0,
                "G.7 the serving open ACCEPTS a file longer than page zero declares and reaches SERVING: status=" + std::to_string(served.exit_status) + " " + served.first_line);
      gr::Bytes after_tail;
      f.Require(gr::FileLength(path) == declared + tail && gr::PRead(path, declared, after_tail, tail), "G.7 serving + shutdown left the file's length alone");
      f.Require(after_tail == gr::Bytes(tail, 0xEE), "G.7 the unaccounted tail is byte-identical after the serving open and shutdown (it is never touched)");
      f.Note("G.7 the tail is surfaced as a message vector by the ordinary-open discovery (NativeOpenDiscoveryResult::extent); the serving open does not carry it in its report (remaining)");
    } else {
      f.Require(false, "G.7 no --serving-bin: the served open of a file with a tail could not be run");
    }
    {
      gr::OpenFile raw(path, true);
      f.Require(raw.ok && raw.sink->TruncateTo(declared).ok(), "G.7 the tail is cut again (the proof ends on a whole number of pages)");
    }
    rep.Report("G.7 the serving open accepts and does not touch an unaccounted tail", f);
  }
  return rep.Finish("r0_growth", S, fixture);
}
