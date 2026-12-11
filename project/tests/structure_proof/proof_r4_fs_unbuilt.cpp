// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_PROOF_R4_FS_UNBUILT (filespace catalog P4a). RED WITH ITS PURPOSE: what ADD FILESPACE does not do yet, each a named failing line so the
// default ctest keeps showing it until it is built and proven (then the line moves into proof_r4_fs_add as a real check). Registered once (no page size).

#include <cstdio>

int main() {
  std::printf("PROOF r4_fs_unbuilt (size independent)\n");
  int failures = 0;
  const char* first = nullptr;
  const auto fail = [&](const char* what, const char* cause) {
    std::printf("U FAIL %s: %s\n", what, cause);
    if (!first) first = what;
    ++failures;
  };
  fail("U.1 a USER (+ one role) ADD", "the authorization projection is rooted at service principals only; no native user/grant creation exists to test it (owner Q3: RED until P7)");
  fail("U.2 refusal evidence", "an admission refusal writes no audit entry (only the committed ADD's request/outcome entries exist)");
  fail("U.3 locator subdirectories and kinds 2/3", "kind 1 is one path component in the root's directory; kinds 2/3 need the sysarch right (P7)");
  fail("U.4 reuse of a provably-own orphan file at the locator", "an existing file at the locator is always LOCATOR_IN_USE (cases ii/iii not built)");
  fail("U.5 orphan reclaim", "FCMA's orphan slot retirement + file unlink and PAMA's orphan pages are not built: an orphan stays reported FILESPACE.ORPHAN_MEMBER");
  fail("U.6 directory successor page (A6)", "a full head directory page is DIRECTORY_FULL");
  // OLD: U.7 live admission (P4b) -- built (owner 2026-12-11): proof_r4_fs_live. NEW: what the live member does not do yet.
  fail("U.10 allocation into a live member (P5)", "the admitted member is readable through the cohort but no allocation, PAMA pass or growth targets it "
                                                   "(SB_CLARIFY_ALL_FILESPACES_ALL_PAGE_TYPES)");
  fail("U.8 the other management entry points (drop, state edits, shadow add, promote, show)", "FILESPACE.OPERATION_NOT_BUILT");
  fail("U.9 epoch re-check at the publish step", "no catalog-root advance after commit exists to compare against (plan departure, recorded)");
  std::printf("PROOF_RED r4_fs_unbuilt failures=%d\n", failures);
  std::printf("FIRST_FAILING_LINE %s\n", first ? first : "");
  return failures == 0 ? 0 : 1;
}
