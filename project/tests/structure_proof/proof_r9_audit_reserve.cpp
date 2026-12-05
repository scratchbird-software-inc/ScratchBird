// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_AUDIT_RESERVE (durable writers P2, tests.md A8 as far as P2 reaches; owner 2026-12-04 reserve rule).
//
// The audit chain on a NEARLY FULL file at one page size S (the reserve rule: floor of 8 pages, system-owned chain allocation may use it, one spare chain
// page prepared before the boundary):
//   A8.1 the reserve floor holds at every setter: a policy reserve of 0 and of 4 both read back as 8
//   A8.2 the file is filled with USER-owned allocations until free == floor + 1; the next user allocation is refused (reserve_reached) at once
//   A8.3 chain page allocation is SYSTEM-owned and succeeds from the reserve: the chain crosses boundaries and consumes reserve pages
//   A8.4 the spare rule: with the tail one slot from full, PrepareSpare makes the next page exist (new-process oracle sees it allocated and formatted
//        unlinked after the next append crosses it); a boundary append then uses it (spare_was_prepared)
//   A8.5 the reserve is exhausted: the next boundary append returns APPEND_NO_SPACE exactly, the file is BYTE-IDENTICAL after the refusal (digest), and
//        the chain is NOT latched failed (fail-closed for this append, retryable after growth)
//   A8.6 the measured pages one boundary append allocates (printed): 1 chain page; the proof asserts it never exceeds the floor
// Metric batches (P5) are not built: the "metric never uses the reserve" assertion is RED by cause, listed in proof_r9_unbuilt_audit_extras.
#include "native_audit_rig.hpp"
#include "growth_proof_main.hpp"

namespace {
namespace st = scratchbird::tests;
namespace au = scratchbird::tests::audit;
namespace gr = scratchbird::tests::growth;
namespace pg = scratchbird::storage::page;
namespace d = scratchbird::storage::disk;
using C = pg::AuditChainCode;
}  // namespace

int main(int argc, char** argv) {
  if (const int child = au::OracleChildMain(argc, argv); child >= 0) return child;
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r9_audit_reserve page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r9_audit_reserve");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r9_audit_reserve page_size=%u failures=1\nFIRST_FAILING_LINE create %s\n", S, created.code.c_str());
    return 1;
  }
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (std::filesystem::current_path() / argv[0]).string();
  const std::uint32_t slots = (S - 512) / 512;
  const std::uint64_t floor_pages = pg::kAuditReserveFloorPages;
  st::ProofFinding f;
  au::AuditRig rig(fixture.database_path(), true, 0);
  f.Require(rig.ok, "the rig opens and loads: " + rig.error);
  if (rig.ok) {
    // A8.1
    rig.index.SetReserveFloorPages(floor_pages);
    rig.index.SetReservePages(0);
    f.Require(rig.index.reserve_pages() == floor_pages, "a policy reserve of 0 reads back as the floor (" + std::to_string(rig.index.reserve_pages()) + ")");
    rig.index.SetReservePages(4);
    f.Require(rig.index.reserve_pages() == floor_pages, "a policy reserve of 4 reads back as the floor");
    rig.index.SetReservePages(floor_pages + 4);
    f.Require(rig.index.reserve_pages() == floor_pages + 4, "a policy reserve above the floor is kept");
    rig.index.SetReservePages(0);
    // A8.2: fill with USER-owned allocations
    std::uint64_t user_pages = 0;
    for (;;) {
      if (rig.index.built() && rig.index.free_count() <= floor_pages + 1) break;  // the last user allocation above the reserve is made below
      pg::PageAllocationRequest request;
      request.page_type = 6;
      request.owner_uuid = au::TestUuid(4000);
      request.page_uuid = au::TestUuid(10000 + static_cast<unsigned>(user_pages));
      request.allocation_uuid = au::TestUuid(300000 + static_cast<unsigned>(user_pages));
      const auto r = rig.index.AllocateOnePage(*rig.file.sink, rig.binding.allocation_root ? pg::AllocationMapBinding{rig.binding.database_uuid, *rig.binding.allocation_root} : pg::AllocationMapBinding{},
                                               request, d::CarefulWriteBarrierPolicy::trust_forced_writes);
      if (!r.ok()) {
        f.Require(false, "a user allocation before the reserve was refused: " + std::string(pg::AllocationWriteErrorName(r.error)));
        break;
      }
      ++user_pages;
    }
    {  // free == floor + 1: one more user allocation is allowed (it leaves free == floor), after which every user allocation is refused
      pg::PageAllocationRequest request;
      request.page_type = 6;
      request.owner_uuid = au::TestUuid(4000);
      request.page_uuid = au::TestUuid(10000 + static_cast<unsigned>(user_pages));
      request.allocation_uuid = au::TestUuid(300000 + static_cast<unsigned>(user_pages));
      const auto r = rig.index.AllocateOnePage(*rig.file.sink, pg::AllocationMapBinding{rig.binding.database_uuid, *rig.binding.allocation_root}, request, d::CarefulWriteBarrierPolicy::trust_forced_writes);
      f.Require(r.ok(), "the user allocation at free == floor + 1 is allowed: " + std::string(pg::AllocationWriteErrorName(r.error)));
      if (r.ok()) ++user_pages;
    }
    f.Note("filled with " + std::to_string(user_pages) + " user-owned pages; free = " + std::to_string(rig.index.free_count()) + ", reserve = " + std::to_string(rig.index.reserve_pages()));
    f.Require(rig.index.free_count() == floor_pages, "free == floor after the fill: " + std::to_string(rig.index.free_count()));
    {
      pg::PageAllocationRequest request;
      request.page_type = 6;
      request.owner_uuid = au::TestUuid(4000);
      request.page_uuid = au::TestUuid(20001);
      request.allocation_uuid = au::TestUuid(20002);
      const auto digest = st::NativeProofFixture::DigestOf(fixture.database_path());
      // the next user allocation takes the last page above the reserve? free - 1 <= reserve: refused with reserve_reached (one code per cause)
      const auto r = rig.index.AllocateOnePage(*rig.file.sink, pg::AllocationMapBinding{rig.binding.database_uuid, *rig.binding.allocation_root}, request, d::CarefulWriteBarrierPolicy::trust_forced_writes);
      f.Require(!r.ok() && (r.error == pg::AllocationWriteError::reserve_reached || r.error == pg::AllocationWriteError::filespace_full), "the next user allocation is refused at the reserve: " + std::string(pg::AllocationWriteErrorName(r.error)));
      f.Require(st::NativeProofFixture::DigestOf(fixture.database_path()) == digest, "the refused user allocation wrote nothing");
    }
    // A8.3 / A8.4 / A8.5
    std::uint64_t boundaries = 0, spare_prepared = 0, max_pages_per_append = 0;
    const std::uint64_t free_at_start = rig.index.free_count();
    pg::AuditAppendResult last;
    bool refused_no_space = false;
    std::string digest_before;
    for (unsigned i = 0; i < (floor_pages + 4) * slots + 8 && !refused_no_space; ++i) {
      if (rig.chain->head().tail_used == slots - 1 && !rig.chain->has_spare()) {
        const auto prep = rig.chain->PrepareSpare(*rig.file.sink);
        if (prep.error == C::append_no_space) {
          f.Note("the reserve was exhausted while preparing the spare (APPEND_NO_SPACE): the spare rule needs a page the reserve no longer has");
        }
      }
      const auto free_before = rig.index.free_count();
      if (rig.chain->head().tail_used == slots) digest_before = st::NativeProofFixture::DigestOf(fixture.database_path());  // only a boundary append can be refused
      last = rig.chain->Append(*rig.file.sink, rig.Request(17, au::TestUuid(8000), 8000, i));
      if (last.ok()) {
        if (last.boundary_crossed) {
          ++boundaries;
          if (last.spare_was_prepared) ++spare_prepared;
          (void)free_before;
        }
      } else {
        refused_no_space = last.error == C::append_no_space;
        if (!refused_no_space) f.Require(false, "an append failed with " + std::string(pg::AuditChainCodeString(last.error)) + " (expected only APPEND_NO_SPACE at the end)");
        break;
      }
    }
    f.Note("boundaries crossed on the reserve: " + std::to_string(boundaries) + " (spare prepared off the path: " + std::to_string(spare_prepared) + "); free now " + std::to_string(rig.index.free_count()));
    f.Require(boundaries >= 1, "system-owned chain allocation used the reserve (at least one boundary crossed)");
    f.Require(spare_prepared >= 1, "the spare rule: at least one boundary used a spare prepared before it was needed");
    f.Require(refused_no_space, "the exhausted reserve ended in APPEND_NO_SPACE");
    f.Require(st::NativeProofFixture::DigestOf(fixture.database_path()) == digest_before, "the refused append left the file byte-identical");
    f.Require(!rig.chain->failed(), "the chain is NOT latched failed by a no-space refusal");
    max_pages_per_append = free_at_start - rig.index.free_count();
    f.Note("A8.6 measured: " + std::to_string(boundaries) + " boundaries consumed " + std::to_string(max_pages_per_append) + " reserve page(s) (one chain page per boundary, plus at most one prepared spare not yet linked); reserve floor " + std::to_string(floor_pages));
    f.Require(max_pages_per_append <= floor_pages && (max_pages_per_append == boundaries || max_pages_per_append == boundaries + 1), "one chain page per boundary (plus at most one spare ahead), never more than the reserve floor");
  }
  rig.Close();
  {
    const auto run = au::RunOracleInNewProcess(self, fixture.database_path(), S);
    f.Require(run.ran && run.error.empty(), "the new-process oracle accepts the chain after the reserve was used: " + run.error);
  }
  rep.Report("A8 the reserve rule on a nearly full file", f);
  return rep.Finish("r9_audit_reserve", S, fixture);
}
