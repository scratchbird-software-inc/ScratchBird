// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_CAPACITY (owner 2026-12-01; SB_CLARIFY_MIN_TOTAL_PAGES_4096).
//
// The production create has a smallest and a largest total_pages per page size. Below the smallest the catalog seed (the pages that
// must exist at create) does not fit: DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT. Above the largest the allocation maps exceed the
// page size's image budget: DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE. This proof finds both by bisection through the production create
// (NativeProofFixture::Create), asserts the refusal code on the failing side of each bound and success on the passing side, and
// records the numbers. A smaller page needs MORE pages for the same seed, so at 4096 the minimum is larger than the 512 pages the
// native tests use at the larger sizes; the owner-approved test-side scaling is 2048 pages at 4096.

#include "native_proof_fixture.hpp"

#include "filespace_bootstrap.hpp"

#include <cstdio>
#include <memory>
#include <string>

namespace {
namespace st = scratchbird::tests;
namespace d = scratchbird::storage::disk;

int failures = 0;
std::string first_failure;
void Require(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) {
    ++failures;
    if (first_failure.empty()) first_failure = what;
  }
}
st::ProofCreateOutcome TryCreate(std::uint32_t size, std::uint64_t pages) {
  st::NativeProofFixture fixture(size, "r0_capacity");
  return fixture.Create(pages);
}
bool Insufficient(const st::ProofCreateOutcome& o) { return !o.ok && o.code == "DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT"; }
bool Excessive(const st::ProofCreateOutcome& o) { return !o.ok && o.code == "DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE"; }
}  // namespace

int main(int argc, char** argv) {
  const std::uint32_t size = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(size)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_capacity page_size=%u%s\n", size, size == 4096 ? " (tentative size)" : "");
  // The measured bounds (bisection through the production create, 2026-12-02; capacity-measured.txt).  The proof checks each bound with a few
  // creates instead of bisecting (a bisection took longer than the test timeout).  OLD: the proof bisected.
  struct Bounds { std::uint32_t size; std::uint64_t minimum; std::uint64_t maximum; };  // maximum 0: above the 1 GiB probe bound, not asserted
  // OLD (before durable writers P2; same measurement method): 4096: 1367 / 19710, 8192: 656 / 22302, 16384: 313 / 24600, 32768: 164, 65536: 92, 131072: 59.
  // NEW (2027-01-27, MEASURED by `--measure` through the production create after the create gained the audit chain's genesis page and the anchor row):
  // the minimum rises by one page at every size but 4096 (two: the page-zero region page shifts with it), because the genesis page is one more page that
  // must exist at create; the maximum falls by 54 (4096), 59 (8192) and 123 (16384) pages because the images the create assembles in memory (the
  // image budget) now include the genesis page and its anchor row. 32768..131072 have no asserted maximum. No assertion was loosened: the same checks
  // run against the re-measured numbers.
  // NEW (filespace catalog P1/P2, 2027-01-31): RE-MEASURED with `--measure` after the first filespace's catalog payload became version 2 (488 bytes, was 464) and the
  // directory became the in-place SBFDIR03 (still one page): all six recorded bounds are UNCHANGED (4096 1369/19656, 8192 657/22243, 16384 314/24477, 32768 165, 65536 93,
  // 131072 60; evidence 2027-01-31-filespace-p0-p2/capacity-measured.txt). Nothing was loosened.
  constexpr Bounds kBounds[] = {{4096, 1369, 19656}, {8192, 657, 22243}, {16384, 314, 24477},
                                {32768, 165, 0}, {65536, 93, 0}, {131072, 60, 0}};
  const Bounds* bounds = nullptr;
  for (const auto& entry : kBounds) if (entry.size == size) bounds = &entry;
  // NEW (durable writers P2, 2027-01-27): `--measure` re-measures both bounds by bisection (a window of 64 pages above and 320 below the recorded maximum, 8 below and 64 above the minimum) and prints them;
  // it is a measuring aid for updating kBounds, never part of the ctest registration. The recorded numbers are changed only by what it prints.
  for (int i = 1; i < argc; ++i)
    if (std::string(argv[i]) == "--measure") {
      const Bounds* old = nullptr;
      for (const auto& entry : kBounds) if (entry.size == size) old = &entry;
      if (!old) return 2;
      std::uint64_t lo = old->minimum > 8 ? old->minimum - 8 : 1, hi = old->minimum + 64;  // lo fails (insufficient), hi succeeds
      while (hi - lo > 1) {
        const auto mid = lo + (hi - lo) / 2;
        (TryCreate(size, mid).ok ? hi : lo) = mid;
      }
      std::printf("MEASURED minimum at %u = %llu (recorded %llu)\n", size, static_cast<unsigned long long>(hi), static_cast<unsigned long long>(old->minimum));
      if (old->maximum) {
        std::uint64_t ok = old->maximum > 320 ? old->maximum - 320 : 1, bad = old->maximum + 64;  // ok succeeds, bad is refused
        while (bad - ok > 1) {
          const auto mid = ok + (bad - ok) / 2;
          (TryCreate(size, mid).ok ? ok : bad) = mid;
        }
        std::printf("MEASURED maximum at %u = %llu (recorded %llu)\n", size, static_cast<unsigned long long>(ok), static_cast<unsigned long long>(old->maximum));
      }
      return 0;
    }
  Require(bounds != nullptr, "the page size has measured capacity bounds");
  if (!bounds) { std::printf("PROOF_RED page_size=%u\n", size); return 1; }
  std::printf("MINIMUM total_pages at %u = %llu\n", size, static_cast<unsigned long long>(bounds->minimum));
  Require(TryCreate(size, bounds->minimum).ok, "a create at the minimum (" + std::to_string(bounds->minimum) + " pages) succeeds");
  const auto below = TryCreate(size, bounds->minimum - 1);
  Require(Insufficient(below), "a create at minimum - 1 is refused DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT, got ok=" + std::to_string(below.ok) + " code=" + below.code);
  if (size == 4096) {
    Require(bounds->minimum > 512, "at 4096 the minimum exceeds the 512 pages the larger sizes' native tests use");
    Require(bounds->minimum <= 2048, "at 4096 the minimum is within the 2048 pages the native tests use at 4096");
  }
  if (bounds->maximum) {
    std::printf("MAXIMUM total_pages at %u = %llu\n", size, static_cast<unsigned long long>(bounds->maximum));
    Require(TryCreate(size, bounds->maximum).ok, "a create at the maximum (" + std::to_string(bounds->maximum) + " pages) succeeds");
    const auto above = TryCreate(size, bounds->maximum + 1);
    Require(Excessive(above), "a create at maximum + 1 is refused DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE, got ok=" + std::to_string(above.ok) + " code=" + above.code + " detail=" + above.detail);
  } else {
    std::printf("MAXIMUM total_pages at %u: above the 1 GiB probe bound, not asserted\n", size);
  }
  std::printf("PROOF_%s page_size=%u failures=%d\n", failures == 0 ? "GREEN" : "RED", size, failures);
  if (failures) std::printf("FIRST_FAILING_LINE %s\n", first_failure.c_str());
  return failures == 0 ? 0 : 1;
}
