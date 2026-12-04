// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R2_GROWTH_AGENTS_UNBUILT (native growth S9/S10, owner 2026-12-04; plan 2027-01-25-growth-agents/plan.md section 4).
//
// RED WITH ITS PURPOSE (owner 2026-12-01 item 5: unbuilt features get a full definition and a test that stays red with the recorded cause; tests-must-stay-honest).
// Size-independent (registered once). The pieces of the agent half of growth that are NOT built, each with its cause and spec pointer. The only mechanically
// checked fact is the audit-chain page type's registry status (a reservation is not product support: SB_RULE reservation != implementation); the other causes
// are the survey's findings (plan section 2) and flip only when their writers/surfaces exist and this proof is rewritten to exercise them:
//   U.1 durable agent EVIDENCE rows after reopen (growth_requested before the effect, growth_completed before capacity_granted: tests F9/F8). Cause: no native
//       writer for an agent-evidence row exists; the one native audit event is catalog.metadata_change (a catalog change), a growth is not one.
//   U.2 METRIC rows in type-7 metric pages of filespace 0 (F10). Cause: metric_history_page is a body validator with no producer; StageNativeMetricQueuedObservation
//       writes through physical_mga_cow_store (the retired side-file stack, header at offset 0 is the legacy one); rungs 5 and 7 are unbuilt.
//   U.3 AUDIT-CHAIN entries (PAGE_TYPE_AUDIT_CHAIN pages + a catalog anchor row, F11). Cause: the page type's registry status is `reserved`; no producer, no consumer.
//   U.4 authorization of agent runs against per-agent-type principals and rights (F7). Cause: a native file provisions ONE principal (L5's service principal);
//       DR-INTERNAL-PRINCIPAL-001 forbids synthesizing more; the pack lacks OBS_AGENT_CONTROL / OBS_AGENT_ACTION_APPROVE for the FCMA role (design 4.5, N1).
//   U.5 the engine API / SBLR growth command with replay and RETRY_CONFLICT at the surface (F13, S8). Only the in-process message entry exists.
//   U.6 the policy carrier (S7): the values are one provisional in-code table, not storage_action v2 rows with universal UUIDs.
//   U.7 shadow growth (H3) and non-zero filespaces (H1/H2): no filespace catalog exists (S11); the shadow hook is not built.
//   U.8 the embedded open without agents (F14): the native embedded open is itself refused (DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED).
#include "page_registry.hpp"

#include <cstdio>

int main() {
  namespace pg = scratchbird::storage::page;
  namespace disk = scratchbird::storage::disk;
  std::printf("PROOF r2_growth_agents_unbuilt (size independent)\n");
  int failures = 0;
  const auto fail = [&](const char* what, const char* cause) {
    std::printf("U FAIL %s: %s\n", what, cause);
    ++failures;
  };
  const auto audit = pg::LookupPageFamily(disk::PageType::audit_chain);
  const bool audit_implemented = audit.ok() && audit.descriptor.registry_status == pg::PageRegistryStatus::implemented;
  std::printf("  note audit_chain registry status: %s\n", audit.ok() ? pg::PageRegistryStatusName(audit.descriptor.registry_status) : "lookup failed");
  if (!audit_implemented) fail("U.3 audit-chain entries", "PAGE_TYPE_AUDIT_CHAIN is reserved (no producer, no consumer, no anchor row)");
  fail("U.1 durable agent evidence rows", "no native evidence-row writer; the only native audit event is catalog.metadata_change");
  fail("U.2 metric rows in type-7 pages", "no native metric-page producer (metric_history_page is a validator; the recording helper writes through the retired side-file stack)");
  fail("U.4 per-agent principals and rights", "the native file provisions one principal; DR-INTERNAL-PRINCIPAL-001 forbids synthesizing more; pack rights incomplete");
  fail("U.5 engine API / SBLR growth command", "S8 not built: only the in-process message entry exists");
  fail("U.6 policy carrier", "S7 not built: the values are one provisional in-code table");
  fail("U.7 shadow growth and non-zero filespaces", "no filespace catalog (S11)");
  fail("U.8 embedded open without agents", "the native embedded open is refused (DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED)");
  std::printf("PROOF_RED r2_growth_agents_unbuilt failures=%d\n", failures);
  std::printf("FIRST_FAILING_LINE U.3 audit-chain entries or U.1 evidence rows: no native writer exists (plan section 4)\n");
  return failures == 0 ? 0 : 1;
}
