// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "database_format.hpp"
#include "filespace_bootstrap.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>

namespace {

namespace disk = scratchbird::storage::disk;

bool Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    return false;
  }
  return true;
}

bool SupportedSetIsExact() {
  constexpr std::array<scratchbird::core::platform::u32, 6> expected = {
      4096, 8192, 16384, 32768, 65536, 131072};
  return Expect(disk::kSupportedDatabasePageSizes == expected,
                "public first-release page-size profile changed unexpectedly");
}

// NEW (owner 2026-12-01): the canonical filespace page-profile table lists the SAME six sizes as the legacy list, 4096 is
// marked tentative and only 4096 is.  OLD: the table held five rows and disagreed with kSupportedDatabasePageSizes.
bool CanonicalTableMatchesAndMarksTentative() {
  bool ok = Expect(disk::kCanonicalFilespacePageProfiles.size() == disk::kSupportedDatabasePageSizes.size(),
                   "canonical page-profile table and the supported-size list differ in length");
  // The table is deliberately ordered 8192..131072 then 4096 (see filespace_bootstrap.hpp); compare as sets by size.
  for (const auto size : disk::kSupportedDatabasePageSizes) {
    const auto* row = disk::FindCanonicalFilespacePageProfileForSize(size);
    ok = Expect(row != nullptr, "a supported page size has no canonical page-profile row") && ok;
    if (!row) continue;
    ok = Expect(row->tentative == (size == 4096), "only the 4096 row is tentative") && ok;
    ok = Expect(disk::FindCanonicalFilespacePageProfile(row->uuid) == row,
                "canonical page-profile lookup by UUID does not return its row") && ok;
    // The page-zero region: 2 pages at 4096, 1 page at 8192 and above (offsets 0..7040 stay).
    ok = Expect(disk::FilespacePageZeroRegionPages(size) == (size == 4096 ? 2u : 1u),
                "page-zero region is not 2 pages at 4096 and 1 page above") && ok;
  }
  ok = Expect(disk::FindCanonicalFilespacePageProfileForSize(2048) == nullptr &&
              disk::FindCanonicalFilespacePageProfileForSize(12288) == nullptr,
              "a size in no profile row was found") && ok;
  return ok;
}

bool SupportedSizesAreAccepted() {
  bool ok = true;
  for (const auto page_size : disk::kSupportedDatabasePageSizes) {
    ok = Expect(disk::IsSupportedDatabasePageSize(page_size),
                "supported page size was rejected") && ok;
    ok = Expect(static_cast<scratchbird::core::platform::u32>(disk::PageSizeProfileFor(page_size)) == page_size,
                "page-size profile conversion changed the value") && ok;
  }
  return ok;
}

bool UnsupportedSizesAreRejected() {
  constexpr std::array<scratchbird::core::platform::u32, 13> rejected = {
      0, 512, 1000, 1024, 1536, 2048, 12345,
      262144, 524288, 1048576, 1048577, 2097152, 4194304};
  bool ok = true;
  for (const auto page_size : rejected) {
    ok = Expect(!disk::IsSupportedDatabasePageSize(page_size),
                "unsupported page size was accepted") && ok;
    disk::DatabaseHeader header;
    header.page_size = page_size;
    const auto validation = disk::ValidateDatabaseHeader(header);
    ok = Expect(!validation.ok(),
                "database header validation accepted unsupported page size") && ok;
  }
  return ok;
}

}  // namespace

int main() {
  bool ok = true;
  ok = SupportedSetIsExact() && ok;
  ok = CanonicalTableMatchesAndMarksTentative() && ok;
  ok = SupportedSizesAreAccepted() && ok;
  ok = UnsupportedSizesAreRejected() && ok;
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
